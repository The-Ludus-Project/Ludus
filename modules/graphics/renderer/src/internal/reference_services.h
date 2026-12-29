#pragma once
// Included only by renderer.cpp: captured jobs retain the existing snapshot,
// mesh and material incarnations, while RHI retains accepted native work.

#include "../../shaders/wave_connection_layout.h"
#include "ggx_albedo_table.h"
#include "ltc_table_data.h"
#include "reference_data.h"
#include "reference_hdr_format.h"
#include "reference_pane_shadow.h"
#include "reference_subsurface.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/hash/hash.hpp>

#include <cstring>

namespace ludus::graphics::renderer
{
namespace
{
using internal::ReferenceJob;
using internal::ReferenceStage;
using internal::ReferenceTriangle;
// Padding-free fingerprint schema: binary32/u32 = 4 bytes, u64 = 8 bytes.
// Triangle: positions/normals, UVs, geometric normal/error, area and two IDs.
// Instance: source ID, color/emission pitches and hashes, 14 scalars, 14 enum/image words including emitter sidedness.
// Map extension: pitch/hash, normal strength, tag/format/dimensions/reserved.
// Light: source ID/kind, RGB/intensity, position/direction/range/cone scalars.
constexpr usize FINGERPRINT_TRIANGLE_BYTES = sizeof(float32) * 3 * 3 * 2 + sizeof(float32) * 3 * 2 +
                                             sizeof(float32) * 2 * 3 + sizeof(float32) + 2 * sizeof(uint32) +
                                             sizeof(float32) * 3 * 2 * 4;
constexpr usize FINGERPRINT_INSTANCE_BYTES = 7 * sizeof(uint64) + 14 * sizeof(float32) + 14 * sizeof(uint32);
constexpr usize FINGERPRINT_SURFACE_MAP_BYTES = 3 * sizeof(uint64) + sizeof(float32) + 5 * sizeof(uint32);
constexpr usize FINGERPRINT_LIGHT_BYTES = sizeof(uint64) + sizeof(uint32) + 13 * sizeof(float32);
constexpr usize FINGERPRINT_ENVIRONMENT_BYTES = 3 * sizeof(float32);
// A directional light with an apparent disk appends its angular radius; a delta light hashes no extra bytes.
[[nodiscard]] usize GetLightDiskFingerprintBytes(const DirectLight* lights, usize count) noexcept
{
    usize bytes = 0;
    for (usize i = 0; i < count; ++i)
    {
        bytes += lights[i].AngularRadiusRadians != 0 ? sizeof(float32) : 0;
    }
    return bytes;
}
// A distant light with a declared coherence width appends the width; a zero width hashes no extra bytes.
[[nodiscard]] usize GetLightCoherenceFingerprintBytes(const DirectLight* lights, usize count) noexcept
{
    usize bytes = 0;
    for (usize i = 0; i < count; ++i)
    {
        bytes += lights[i].CoherenceWidthMeters != 0 ? sizeof(float32) : 0;
    }
    return bytes;
}
// An environment with a declared coherence width appends the width; a zero width hashes no extra bytes.
[[nodiscard]] constexpr usize GetEnvironmentCoherenceFingerprintBytes(float32 coherenceWidthMeters) noexcept
{
    return coherenceWidthMeters != 0 ? sizeof(float32) : 0;
}
/// Serialized width of one fingerprinted RGB or world-space vector.
constexpr usize FINGERPRINT_VECTOR_BYTES = 3 * sizeof(float32);
// Panel luminaire: source ID, center/tangent/bitangent, half extent and the five beam scalars. A scene without
// luminaires hashes no luminaire bytes, so its fingerprint is unchanged.
constexpr usize FINGERPRINT_LUMINAIRE_BYTES = sizeof(uint64) + 15 * sizeof(float32);
// Analytic surface: source ID, kind and surface index, and the four columns of its transform. A scene without analytic
// surfaces hashes no bytes for them, so its fingerprint is unchanged.
constexpr usize FINGERPRINT_ANALYTIC_COLUMNS = 4;
constexpr usize FINGERPRINT_ANALYTIC_BYTES =
    sizeof(uint64) + 2 * sizeof(uint32) + FINGERPRINT_ANALYTIC_COLUMNS * FINGERPRINT_VECTOR_BYTES;
// The existing interval masks use 0 and 1 for opaque and open below the first boundary.
constexpr uint32 FINGERPRINT_PERFORATED_PLANE = 2;
constexpr uint32 FINGERPRINT_FINITE_PLATE = 3;
// A planar mask appends its canonical boundaries: their count, whether it is open below them, and their positions.
[[nodiscard]] usize GetMaskFingerprintBytes(const Array<internal::ReferenceAnalyticSurface>& surfaces) noexcept
{
    usize bytes = 0;
    for (const internal::ReferenceAnalyticSurface& analytic : surfaces)
    {
        if (analytic.Surface.Kind == AnalyticSurfaceKind::PlanarMask)
        {
            const PlanarMask& mask = analytic.Surface.Mask;
            constexpr usize SEGMENT_BYTES = sizeof(float32) * 2 * 2;
            bytes +=
                2 * sizeof(uint32) +
                (mask.SegmentCount != 0 ? mask.SegmentCount * SEGMENT_BYTES
                                        : content::scene_format::GetPlanarMaskBoundaries(mask).Count * sizeof(float32));
        }
    }
    return bytes;
}
constexpr uint32 FINGERPRINT_SURFACE_MAP_TAG = 0x53555246; // Numeric SURF tag; encoded little-endian.
// A positive-distance skin instance appends a tag and its scattering distance; other instances hash no extra bytes.
constexpr uint32 FINGERPRINT_SUBSURFACE_TAG = 0x53535342; // Numeric BSSS tag; encoded little-endian.
constexpr usize FINGERPRINT_SUBSURFACE_BYTES = sizeof(uint32) + FINGERPRINT_VECTOR_BYTES;
// A closure program's counts, constants, two words per instruction and the operation word and floats of each lobe.
constexpr usize FINGERPRINT_PROGRAM_INSTRUCTION_WORDS = 2;
constexpr usize FINGERPRINT_PROGRAM_BYTES =
    (content::scene_format::MATERIAL_PROGRAM_HEADER_FIELDS +
     content::scene_format::MAX_MATERIAL_PROGRAM_INSTRUCTIONS * FINGERPRINT_PROGRAM_INSTRUCTION_WORDS +
     content::scene_format::MAX_MATERIAL_PROGRAM_LOBES) *
        sizeof(uint32) +
    (content::scene_format::MAX_MATERIAL_PROGRAM_CONSTANTS * content::scene_format::MATERIAL_PROGRAM_COMPONENTS +
     content::scene_format::MAX_MATERIAL_PROGRAM_LOBES * content::scene_format::MATERIAL_PROGRAM_LOBE_FLOATS) *
        sizeof(float32);
/// Four bytes as one little-endian fingerprint word.
[[nodiscard]] constexpr uint32 PackFingerprintBytes(uint8 first, uint8 second, uint8 third, uint8 fourth) noexcept
{
    constexpr uint32 SECOND_LANE_SHIFT = 8;
    constexpr uint32 THIRD_LANE_SHIFT = 16;
    constexpr uint32 FOURTH_LANE_SHIFT = 24;
    return uint32{first} | (uint32{second} << SECOND_LANE_SHIFT) | (uint32{third} << THIRD_LANE_SHIFT) |
           (uint32{fourth} << FOURTH_LANE_SHIFT);
}
/// Append every field of a closure program, so captures of different programs never share a fingerprint.
template <typename WordWriter, typename ScalarWriter>
void AppendMaterialProgramFingerprint(const content::scene_format::MaterialProgram& program,
                                      const WordWriter& word,
                                      const ScalarWriter& scalar) noexcept
{
    for (const uint32 value : {program.Version, program.ConstantCount, program.InstructionCount, program.LobeCount})
    {
        word(value);
    }
    for (const foundation::StaticArray<float32, content::scene_format::MATERIAL_PROGRAM_COMPONENTS>& constant :
         program.Constants)
    {
        for (const float32 value : constant)
        {
            scalar(value);
        }
    }
    for (const content::scene_format::MaterialProgramInstruction& instruction : program.Instructions)
    {
        word(PackFingerprintBytes(static_cast<uint8>(instruction.Opcode),
                                  instruction.Destination,
                                  instruction.OperandA,
                                  instruction.OperandB));
        word(instruction.OperandC);
    }
    for (const content::scene_format::MaterialProgramLobe& lobe : program.Lobes)
    {
        word(PackFingerprintBytes(static_cast<uint8>(lobe.Operation), lobe.WeightRegister, lobe.RoughnessRegister, 0));
        for (const float32 value : lobe.Eta)
        {
            scalar(value);
        }
        for (const float32 value : lobe.K)
        {
            scalar(value);
        }
        scalar(lobe.Power);
    }
}
/// Largest admitted RT1 tile, in pixels.
constexpr uint32 MAXIMUM_REFERENCE_TILE_PIXELS = 2048;
/// Medium absorption RGB (three float32), boundary triangle count (uint32), scattering RGB (three float32) and phase
/// model (uint32: 0 isotropic, 1 Rayleigh) in the LUHDR01 header. Files written before single scattering hold zeros
/// at the scattering offset, and files written before the phase models zero at the phase offset.
constexpr usize HDR_MEDIUM_ABSORPTION_OFFSET = 184;
constexpr usize HDR_MEDIUM_TRIANGLES_OFFSET = 196;
constexpr usize HDR_MEDIUM_SCATTERING_OFFSET = 200;
constexpr usize HDR_MEDIUM_PHASE_OFFSET = 212;
/// Lens fields of the LUHDR01 header, zero without HDR_THIN_LENS_FLAG: aperture diameter and focus distance in world
/// units (zero focus is infinity), the blade count (uint32) and the blade rotation in radians.
constexpr usize HDR_LENS_APERTURE_OFFSET = 216;
constexpr usize HDR_LENS_FOCUS_OFFSET = 220;
constexpr usize HDR_LENS_BLADE_COUNT_OFFSET = 224;
constexpr usize HDR_LENS_BLADE_ROTATION_OFFSET = 228;
constexpr usize HDR_SCENE_FINGERPRINT_OFFSET = 64;
constexpr usize HDR_OPTICAL_WAVELENGTH_OFFSET = 92;

usize GetReferenceGpuBytes(const ReferenceJob& job) noexcept
{
    return job.Compute.Get() != nullptr ? job.Compute->GpuBytes : 0;
}
// Pack the frozen scene with the GPU preview's layout and create the job's device buffers.
Status PrepareReferenceCompute(ReferenceJob& inoutJob, usize cpuRemaining, usize gpuRemaining) noexcept
{
    Array<math::Vector4> data;
    // Copied texels; texelView also covers texels a frozen graph scene uploads in place.
    Array<math::Vector4> texels;
    BorrowedView<const math::Vector4> texelView;
    internal::GpuPreviewUniform uniform;
    // Software BVH leaf ranges address the CPU order, independent of native opacity ranges.
    Status status = PackGpuScene(inoutJob, false, false, cpuRemaining, data, texels, texelView, uniform, nullptr);
    if (status != Status::Ready)
    {
        return status;
    }
    if (internal::IsReferenceResampled(inoutJob.Description.LightSampling) == true)
    {
        uniform.Sampling[2] |= LUDUS_REFERENCE_RESAMPLED_LIGHT_FLAG;
    }
    if (inoutJob.Description.LightSampling == ReferenceLightSampling::ResampledFormFactor)
    {
        uniform.Sampling[2] |= LUDUS_REFERENCE_FORM_FACTOR_TARGET_FLAG;
    }
    if (inoutJob.Description.MaterialProfile == ReferenceMaterialProfile::MultipleScatteringGgx)
    {
        uniform.Sampling[2] |= LUDUS_REFERENCE_MULTIPLE_SCATTERING_FLAG;
    }
    if (inoutJob.Description.VisibleNormalProposal == ReferenceVisibleNormalProposal::SphericalCap)
    {
        uniform.Sampling[2] |= LUDUS_REFERENCE_SPHERICAL_CAP_VNDF_FLAG;
    }
    if (inoutJob.Description.OpticalConnection == ReferenceOpticalConnection::UtdEdgeDiffraction)
    {
        uniform.Sampling[2] |= LUDUS_REFERENCE_UTD_CONNECTION_FLAG;
    }
    if (inoutJob.Description.OpticalConnection == ReferenceOpticalConnection::FraunhoferEdgeDiffraction)
    {
        uniform.Sampling[2] |= LUDUS_REFERENCE_FRAUNHOFER_CONNECTION_FLAG;
    }
    if (inoutJob.Description.OpticalConnection == ReferenceOpticalConnection::UtdMultipleEdgeDiffraction)
    {
        uniform.Sampling[2] |= LUDUS_REFERENCE_UTD_MULTIPLE_EDGE_CONNECTION_FLAG;
    }
    if (inoutJob.Description.OpticalSpectrum == ReferenceOpticalSpectrum::Visible)
    {
        uniform.Sampling[2] |= LUDUS_REFERENCE_VISIBLE_SPECTRUM_FLAG;
    }
    if (inoutJob.Description.OpticalPathSampling == ReferenceOpticalPathSampling::Bidirectional)
    {
        uniform.Sampling[2] |= LUDUS_REFERENCE_BIDIRECTIONAL_FLAG;
    }
    if (inoutJob.Description.OpticalPathSampling == ReferenceOpticalPathSampling::BidirectionalLightSubpaths)
    {
        uniform.Sampling[2] |= LUDUS_REFERENCE_LIGHT_SUBPATHS_FLAG;
    }
    if (inoutJob.Description.OpticalLightSampling == ReferenceOpticalLightSampling::WaveTerms)
    {
        uniform.Sampling[2] |= LUDUS_REFERENCE_WAVE_LIGHT_SAMPLING_FLAG;
    }
    if (inoutJob.Description.OpticalEdgeBoundary == ReferenceOpticalEdgeBoundary::Conducting)
    {
        uniform.Sampling[2] |= LUDUS_REFERENCE_CONDUCTING_EDGE_FLAG;
    }
    // The reference kernel reads BoundsMaximumWorld.w as the one-based start of the polarizer words
    // (renderer_reference_layout.h); render-graph kernels keep the scene generation's high word there.
    uniform.BoundsMaximumWorld.W = 0;
    if (inoutJob.Description.OpticalPolarization == ReferenceOpticalPolarization::Polarimetric)
    {
        uniform.Sampling[2] |= LUDUS_REFERENCE_POLARIZATION_FLAG;
        const usize first = data.GetSize();
        if (first > ~uint32{0} - LUDUS_REFERENCE_POLARIZATION_WORDS ||
            data.TryResize(first + LUDUS_REFERENCE_POLARIZATION_WORDS) == false)
        {
            return Status::OutOfMemory;
        }
        const ReferenceCaptureDescription& description = inoutJob.Description;
        data[first + LUDUS_REFERENCE_POLARIZATION_ANALYZER_WORD] =
            GpuVector(internal::ReferenceNormalize(description.OpticalAnalyzerAxisWorld),
                      description.HasOpticalAnalyzer == true ? 1.0F : 0.0F);
        data[first + LUDUS_REFERENCE_POLARIZATION_LIGHT_WORD] =
            GpuVector(internal::ReferenceNormalize(description.OpticalLightPolarizerAxisWorld),
                      description.HasOpticalLightPolarizer == true ? 1.0F : 0.0F);
        data[first + LUDUS_REFERENCE_POLARIZATION_ELLIPTICITY_WORD] = GpuVector(
            math::Vector3{description.OpticalAnalyzerEllipticity, description.OpticalLightPolarizerEllipticity, 0},
            0);
        data[first + LUDUS_REFERENCE_POLARIZATION_PLATE_NORMAL_WORD] =
            GpuVector(internal::ReferenceNormalize(description.OpticalPlateNormalWorld),
                      description.HasOpticalPlate == true ? 1.0F : 0.0F);
        data[first + LUDUS_REFERENCE_POLARIZATION_PLATE_AXIS_WORD] =
            GpuVector(internal::ReferenceNormalize(description.OpticalPlateAxisWorld),
                      description.OpticalPlateThicknessWorld);
        data[first + LUDUS_REFERENCE_POLARIZATION_PLATE_INDEX_WORD] = {description.OpticalPlateOrdinaryIndex,
                                                                       description.OpticalPlateExtraordinaryIndex,
                                                                       0,
                                                                       0};
        uniform.BoundsMaximumWorld.W = GpuBits(static_cast<uint32>(first) + 1);
    }
    uniform.Options.Y = inoutJob.Description.OpticalWavelengthWorld;
    uniform.Tile[0] = inoutJob.DirectionalLightCount;
    // The preview packer leaves its row band in the other Tile words; the reference kernel reads them as the medium.
    for (usize word = 1; word < internal::GPU_PREVIEW_TILE_COMPONENT_COUNT; ++word)
    {
        uniform.Tile[word] = 0;
    }
    if (internal::HasReferenceMedium(inoutJob.Medium) == true)
    {
        // The medium follows the packed scene (renderer_reference_layout.h): its header, then the corners.
        const internal::ReferenceMediumData& medium = inoutJob.Medium;
        const usize first = data.GetSize();
        const usize words = LUDUS_REFERENCE_MEDIUM_HEADER_WORDS + medium.CornersWorld.GetSize();
        if (first > ~uint32{0} - words || data.TryResize(first + words) == false)
        {
            return Status::OutOfMemory;
        }
        data[first] = {medium.AbsorptionPerWorld.X, medium.AbsorptionPerWorld.Y, medium.AbsorptionPerWorld.Z, 0};
        data[first + 1] = {medium.ScatteringPerWorld.X,
                           medium.ScatteringPerWorld.Y,
                           medium.ScatteringPerWorld.Z,
                           static_cast<float32>(static_cast<uint32>(medium.Phase))};
        for (usize corner = 0; corner < medium.CornersWorld.GetSize(); ++corner)
        {
            const math::Vector3 cornerWorld = medium.CornersWorld[corner];
            data[first + LUDUS_REFERENCE_MEDIUM_HEADER_WORDS + corner] = {cornerWorld.X,
                                                                          cornerWorld.Y,
                                                                          cornerWorld.Z,
                                                                          0};
        }
        static_assert(LUDUS_REFERENCE_MEDIUM_TRIANGLE_WORDS == REFERENCE_MEDIUM_TRIANGLE_CORNERS,
                      "one corner per word");
        uniform.Tile[1] = static_cast<uint32>(first);
        uniform.Tile[2] = static_cast<uint32>(medium.CornersWorld.GetSize() / LUDUS_REFERENCE_MEDIUM_TRIANGLE_WORDS);
    }
    if (inoutJob.Sky.IsEnabled() == true)
    {
        const usize first = data.GetSize();
        const usize words = inoutJob.Sky.Words.GetSize();
        const usize remainingWords = cpuRemaining / sizeof(math::Vector4);
        if (first > ~uint32{0} - words || first + words > remainingWords ||
            texels.GetSize() > remainingWords - (first + words))
        {
            return Status::CapacityExceeded;
        }
        if (data.TryResize(first + words) == false)
        {
            return Status::OutOfMemory;
        }
        for (usize index = 0; index < words; ++index)
        {
            data[first + index] = inoutJob.Sky.Words[index];
        }
        uniform.Tile[LUDUS_REFERENCE_SKY_TILE_COMPONENT] = static_cast<uint32>(first) + 1;
    }
    // The reference shader reserves Options.w for the one-based start of its optional primary-ray words.
    uniform.Options.W = 0;
    if (inoutJob.Description.ProbeRays.IsEmpty() == false)
    {
        const usize first = data.GetSize();
        const usize words = inoutJob.Description.ProbeRays.GetSize() * LUDUS_REFERENCE_PROBE_RAY_WORDS;
        const usize remainingWords = cpuRemaining / sizeof(math::Vector4);
        if (first > ~uint32{0} - words || first + words > remainingWords ||
            texels.GetSize() > remainingWords - (first + words))
        {
            return Status::CapacityExceeded;
        }
        if (data.TryResize(first + words) == false)
        {
            return Status::OutOfMemory;
        }
        usize at = first;
        for (const ReferenceProbeRay& ray : inoutJob.Description.ProbeRays)
        {
            data[at++] = {ray.OriginWorld.X, ray.OriginWorld.Y, ray.OriginWorld.Z, 0};
            data[at++] = {ray.DirectionWorld.X, ray.DirectionWorld.Y, ray.DirectionWorld.Z, 0};
        }
        uniform.Options.W = GpuBits(static_cast<uint32>(first) + 1);
    }
    // The reference kernel reads BoundsMinimumWorld.w as the one-based start of the subsurface block
    // (renderer_reference_layout.h); render-graph kernels keep the scene generation there.
    uniform.BoundsMinimumWorld.W = 0;
    bool hasSubsurface = false;
    for (usize i = 0; i < inoutJob.Scene.InstanceCount; ++i)
    {
        hasSubsurface =
            hasSubsurface == true || internal::HasReferenceSubsurface(*inoutJob.Scene.Instances[i].Surface) == true;
    }
    if (hasSubsurface == true)
    {
        const usize first = data.GetSize();
        const usize triangles = inoutJob.Scene.Triangles.GetSize();
        const usize regionWords =
            (triangles + LUDUS_REFERENCE_SUBSURFACE_REGIONS_PER_WORD - 1) / LUDUS_REFERENCE_SUBSURFACE_REGIONS_PER_WORD;
        const usize words = inoutJob.Scene.InstanceCount + regionWords;
        const usize remainingWords = cpuRemaining / sizeof(math::Vector4);
        if (first >= ~uint32{0} - words || first + words > remainingWords ||
            texels.GetSize() > remainingWords - (first + words))
        {
            return Status::CapacityExceeded;
        }
        if (data.TryResize(first + words) == false)
        {
            return Status::OutOfMemory;
        }
        for (usize i = 0; i < inoutJob.Scene.InstanceCount; ++i)
        {
            data[first + i] = GpuVector(inoutJob.Scene.Instances[i].Surface->SubsurfaceDistanceWorld);
        }
        for (usize word = 0; word < regionWords; ++word)
        {
            StaticArray<float32, LUDUS_REFERENCE_SUBSURFACE_REGIONS_PER_WORD> regions{};
            for (usize lane = 0; lane < LUDUS_REFERENCE_SUBSURFACE_REGIONS_PER_WORD; ++lane)
            {
                const usize triangle = word * LUDUS_REFERENCE_SUBSURFACE_REGIONS_PER_WORD + lane;
                regions[lane] = GpuBits(triangle < triangles ? inoutJob.Scene.Triangles[triangle].SubsurfaceRegion
                                                             : uint32{LUDUS_REFERENCE_SUBSURFACE_NO_REGION});
            }
            constexpr usize LAST_LANE = LUDUS_REFERENCE_SUBSURFACE_REGIONS_PER_WORD - 1;
            data[first + inoutJob.Scene.InstanceCount + word] = {regions[0],
                                                                 regions[1],
                                                                 regions[2],
                                                                 regions[LAST_LANE]};
        }
        uniform.BoundsMinimumWorld.W = GpuBits(static_cast<uint32>(first) + 1);
    }
    if (inoutJob.StrandScene.Spans.IsEmpty() == false)
    {
        const usize first = data.GetSize();
        const usize sceneWords = internal::GetReferenceStrandSceneWordCount(inoutJob.StrandScene);
        const usize appendWords = LUDUS_REFERENCE_STRAND_MATERIAL_WORDS + sceneWords;
        const usize availableWords = cpuRemaining / sizeof(math::Vector4);
        // Reserve the new block while the old scene words and texture staging
        // are still live. Charge both host staging and device geometry copies.
        const usize liveWords = data.GetCapacity() + texels.GetCapacity();
        const usize geometryBytes = inoutJob.StrandScene.ResidentBytes;
        if (appendWords > ~uint32{0} || first > ~uint32{0} - appendWords || liveWords > availableWords ||
            first + appendWords > availableWords - liveWords || geometryBytes > inoutJob.StrandGeometryByteBudget ||
            appendWords > (inoutJob.StrandGeometryByteBudget - geometryBytes) / (2 * sizeof(math::Vector4)))
        {
            return Status::CapacityExceeded;
        }
        if (data.TryEnsureCapacity(first + appendWords) == false || data.TryResize(first + appendWords) == false)
        {
            return Status::OutOfMemory;
        }
        const internal::ReferenceFiberParameters& material = inoutJob.StrandMaterial;
        data[first] = {material.Absorption.X, material.Absorption.Y, material.Absorption.Z, material.Index};
        data[first + 1] = {material.Variance, material.AzimuthalScale, material.TiltRadians, 0};
        const math::Vector3 axisWorld = inoutJob.StrandBacklightDirectionWorld;
        data[first + 2] = {axisWorld.X, axisWorld.Y, axisWorld.Z, inoutJob.ShouldGroupByStrand == true ? 1.0F : 0.0F};
        const usize sceneStart = first + LUDUS_REFERENCE_STRAND_MATERIAL_WORDS;
        if (internal::PackReferenceStrandScene(inoutJob.StrandScene, {data.GetData() + sceneStart, sceneWords}) ==
            false)
        {
            return Status::Failed;
        }
        uniform.Sampling[2] |= LUDUS_REFERENCE_STRAND_FLAG;
        uniform.Tile[1] = static_cast<uint32>(sceneStart);
        uniform.Tile[2] = static_cast<uint32>(first);
    }
    uint32 lensWord = 0;
    if (inoutJob.Lens.RadiusWorld > 0)
    {
        const usize first = data.GetSize();
        if (first >= ~uint32{0} - LUDUS_REFERENCE_LENS_WORDS ||
            data.TryResize(first + LUDUS_REFERENCE_LENS_WORDS) == false)
        {
            return Status::OutOfMemory;
        }
        const internal::ReferenceLensFrame& lens = inoutJob.Lens;
        data[first + LUDUS_REFERENCE_LENS_AXIS_X_WORD] = GpuVector(lens.AxisXWorld, lens.RadiusWorld);
        data[first + LUDUS_REFERENCE_LENS_AXIS_Y_WORD] = GpuVector(lens.AxisYWorld, lens.InverseFocusDistanceWorld);
        data[first + LUDUS_REFERENCE_LENS_FORWARD_WORD] =
            GpuVector(lens.ForwardWorld, static_cast<float32>(lens.BladeCount));
        lensWord = static_cast<uint32>(first) + 1;
    }
    const usize packedBytes = (data.GetSize() + texels.GetSize()) * sizeof(math::Vector4);
    const usize pixels = usize(inoutJob.Description.Width) * inoutJob.Description.Height;
    usize zeroBytes = 0;
    if (foundation::TryMultiply(pixels,
                                internal::GetComputePixelBytes(inoutJob.StrandScene.Spans.IsEmpty() == false),
                                zeroBytes) == false ||
        packedBytes > cpuRemaining || zeroBytes > cpuRemaining - packedBytes)
    {
        return Status::CapacityExceeded;
    }
    zeroBytes = math::Max(zeroBytes, internal::REFERENCE_COMPUTE_STATUS_BYTES);
    Array<uint8> zeros;
    if (zeros.TryResize(zeroBytes) == false)
    {
        return Status::OutOfMemory;
    }
    std::memset(zeros.GetData(), 0, zeros.GetSize());
    internal::ReferenceComputeInputs inputs;
    inputs.Scene = {data.GetData(), data.GetSize()};
    inputs.Texels = texelView;
    inputs.Parameters = {reinterpret_cast<const uint8*>(&uniform), sizeof(uniform)};
    inputs.Zeros = {zeros.GetData(), zeros.GetSize()};
    inputs.LensWord = lensWord;
    inputs.CpuByteLimit = cpuRemaining - packedBytes - math::Min(zeroBytes, cpuRemaining - packedBytes);
    inputs.GpuByteLimit = gpuRemaining;
    return internal::CreateReferenceComputeJob(inputs, inoutJob);
}

bool SameReferenceLight(const DirectLight& a, const DirectLight& b) noexcept
{
    return a.SourceId == b.SourceId && a.Kind == b.Kind && a.Color == b.Color && a.Intensity == b.Intensity &&
           a.Position == b.Position && a.Direction == b.Direction && a.Range == b.Range && a.InnerCos == b.InnerCos &&
           a.OuterCos == b.OuterCos && a.AngularRadiusRadians == b.AngularRadiusRadians &&
           a.CoherenceWidthMeters == b.CoherenceWidthMeters;
}
[[nodiscard]] bool IsSameStrandProfile(const ReferenceJob& job,
                                       const ReferenceStrandCaptureDescription* strandsOrNull) noexcept
{
    if (strandsOrNull == nullptr)
    {
        return job.StrandScene.Spans.IsEmpty();
    }
    const ReferenceStrandCaptureDescription& description = *strandsOrNull;
    const internal::ReferenceFiberParameters& material = job.StrandMaterial;
    if (description.Spans.IsValid() == false || description.Spans.GetSize() != job.StrandScene.Spans.GetSize() ||
        description.GeometryByteBudget != job.StrandGeometryByteBudget ||
        description.BacklightDirectionWorld != job.StrandBacklightDirectionWorld ||
        description.ShouldGroupByStrand != job.ShouldGroupByStrand || description.Absorption != material.Absorption ||
        description.Index != material.Index || description.Variance != material.Variance ||
        description.AzimuthalScale != material.AzimuthalScale || description.TiltRadians != material.TiltRadians)
    {
        return false;
    }
    for (usize index = 0; index < description.Spans.GetSize(); ++index)
    {
        const ReferenceStrandSpan& a = description.Spans[index];
        const ReferenceStrandSpan& b = job.StrandScene.Spans[index];
        if (a.StartRadiusWorld != b.StartRadiusWorld || a.EndRadiusWorld != b.EndRadiusWorld || a.Strand != b.Strand ||
            a.Caps != b.Caps)
        {
            return false;
        }
        constexpr usize CONTROL_COUNT = sizeof(math::CubicBezier3::Control) / sizeof(math::Vector3);
        for (usize control = 0; control < CONTROL_COUNT; ++control)
        {
            if (a.CurveWorld.Control[control] != b.CurveWorld.Control[control])
            {
                return false;
            }
        }
    }
    return true;
}
bool SameReferenceIntegral(const ReferenceJob& a,
                           const ReferenceCaptureDescription& b,
                           const LightSelection& lights,
                           const internal::ReferenceSky& sky) noexcept
{
    const auto& d = a.Description;
    if (d.WorldToClip != b.WorldToClip || d.CameraPosition != b.CameraPosition ||
        d.OrthographicCamera != b.OrthographicCamera || d.ReverseZ != b.ReverseZ || d.InfiniteFar != b.InfiniteFar ||
        d.Width != b.Width || d.Height != b.Height || d.MaxDepth != b.MaxDepth || d.RouletteDepth != b.RouletteDepth ||
        d.SecondaryDistance != b.SecondaryDistance || d.Environment != b.Environment ||
        a.EnvironmentOrNull != Access::GetEnvironment(b.EnvironmentTextureOrNull) || d.TextureMip != b.TextureMip ||
        d.Seed != b.Seed || d.CenterRays != b.CenterRays || d.Lens != b.Lens || d.LightSampling != b.LightSampling ||
        d.MaterialProfile != b.MaterialProfile || d.VisibleNormalProposal != b.VisibleNormalProposal ||
        d.OpticalWavelengthWorld != b.OpticalWavelengthWorld || d.OpticalConnection != b.OpticalConnection ||
        d.OpticalSpectrum != b.OpticalSpectrum || d.OpticalPathSampling != b.OpticalPathSampling ||
        d.OpticalLightSampling != b.OpticalLightSampling || d.OpticalPolarization != b.OpticalPolarization ||
        d.HasOpticalAnalyzer != b.HasOpticalAnalyzer || d.HasOpticalLightPolarizer != b.HasOpticalLightPolarizer ||
        d.OpticalAnalyzerAxisWorld != b.OpticalAnalyzerAxisWorld ||
        d.OpticalLightPolarizerAxisWorld != b.OpticalLightPolarizerAxisWorld ||
        d.OpticalEdgeBoundary != b.OpticalEdgeBoundary ||
        d.OpticalAnalyzerEllipticity != b.OpticalAnalyzerEllipticity ||
        d.OpticalLightPolarizerEllipticity != b.OpticalLightPolarizerEllipticity ||
        d.HasOpticalPlate != b.HasOpticalPlate || d.OpticalPlateNormalWorld != b.OpticalPlateNormalWorld ||
        d.OpticalPlateAxisWorld != b.OpticalPlateAxisWorld ||
        d.OpticalPlateOrdinaryIndex != b.OpticalPlateOrdinaryIndex ||
        d.OpticalPlateExtraordinaryIndex != b.OpticalPlateExtraordinaryIndex ||
        d.OpticalPlateThicknessWorld != b.OpticalPlateThicknessWorld ||
        d.EnvironmentCoherenceWidthMeters != b.EnvironmentCoherenceWidthMeters || a.Sky.Words != sky.Words ||
        d.LightCount != lights.Count || internal::IsSameReferenceMedium(a.Medium, b.MediumOrNull) == false ||
        IsSameStrandProfile(a, b.StrandsOrNull) == false)
    {
        return false;
    }
    if (d.ProbeRays.GetSize() != b.ProbeRays.GetSize())
    {
        return false;
    }
    for (usize index = 0; index < d.ProbeRays.GetSize(); ++index)
    {
        if (d.ProbeRays[index] != b.ProbeRays[index])
        {
            return false;
        }
    }
    for (usize i = 0; i < lights.Count; ++i)
    {
        if (SameReferenceLight(a.Lights[i], lights.Lights[i]) == false)
        {
            return false;
        }
    }
    return true;
}
[[nodiscard]] bool IsReferenceLensValid(const ReferenceCaptureDescription& description) noexcept
{
    const ReferenceThinLens& lens = description.Lens;
    if (math::IsFinite(lens.ApertureDiameterWorld) == false || lens.ApertureDiameterWorld < 0)
    {
        return false;
    }
    if (lens.ApertureDiameterWorld == 0)
    {
        return true;
    }
    const bool isFocusValid = lens.IsFocusedAtInfinity == true ||
                              (math::IsFinite(lens.FocusDistanceWorld) == true && lens.FocusDistanceWorld > 0 &&
                               math::IsFinite(1 / lens.FocusDistanceWorld) == true);
    const bool isShapeValid = lens.BladeCount == 0 || (lens.BladeCount >= MIN_REFERENCE_APERTURE_BLADES &&
                                                       lens.BladeCount <= MAX_REFERENCE_APERTURE_BLADES);
    return isFocusValid == true && isShapeValid == true && math::IsFinite(lens.BladeRotationRadians) == true &&
           description.OrthographicCamera == false && description.ProbeRays.IsEmpty() == true;
}
Status ValidateReferenceDescription(const ReferenceCaptureDescription& d, LightSelection& lights) noexcept
{
    if (d.Width == 0 || d.Height == 0 || d.Width > 16384 || d.Height > 16384 || d.TargetSamples == 0 ||
        d.TargetSamples >= (uint32{1} << 24) || d.MaxDepth == 0 || d.MaxDepth > LUDUS_REFERENCE_MAX_DEPTH ||
        d.RouletteDepth == 0 || d.RouletteDepth > 64 || math::IsFinite(d.SecondaryDistance) == false ||
        d.SecondaryDistance <= 0 || d.SecondaryDistance > 2000000 ||
        internal::ReferenceColor(d.Environment, 10000) == false || d.TextureMip >= 16)
    {
        return Status::InvalidDescription;
    }
    if (math::IsFinite(d.EnvironmentCoherenceWidthMeters) == false || d.EnvironmentCoherenceWidthMeters < 0 ||
        d.EnvironmentCoherenceWidthMeters > MAX_DISTANT_COHERENCE_WIDTH_METERS)
    {
        return Status::InvalidDescription;
    }
    if (IsReferenceLensValid(d) == false)
    {
        return Status::InvalidDescription;
    }
    if (d.ProbeRays.IsEmpty() == false)
    {
        constexpr float32 UNIT_LENGTH_TOLERANCE = 0.00001F;
        if (d.ProbeRays.IsValid() == false || d.ProbeRays.GetSize() != static_cast<usize>(d.Width) * d.Height)
        {
            return Status::InvalidDescription;
        }
        for (const ReferenceProbeRay& ray : d.ProbeRays)
        {
            const math::Vector3 pointWorld = ray.OriginWorld;
            if (math::IsFinite(pointWorld) == false || math::IsFinite(ray.DirectionWorld) == false ||
                math::Abs(pointWorld.X) > MAX_REFERENCE_MEDIUM_COORDINATE_WORLD ||
                math::Abs(pointWorld.Y) > MAX_REFERENCE_MEDIUM_COORDINATE_WORLD ||
                math::Abs(pointWorld.Z) > MAX_REFERENCE_MEDIUM_COORDINATE_WORLD ||
                math::Abs(math::LengthSquared(ray.DirectionWorld) - 1) > UNIT_LENGTH_TOLERANCE)
            {
                return Status::InvalidDescription;
            }
        }
    }
    if (d.LightSampling != ReferenceLightSampling::UniformArea &&
        d.LightSampling != ReferenceLightSampling::SeparateDirectional &&
        internal::IsReferenceResampled(d.LightSampling) == false)
    {
        return Status::InvalidDescription;
    }
    if (d.MaterialProfile != ReferenceMaterialProfile::SingleScattering &&
        d.MaterialProfile != ReferenceMaterialProfile::MultipleScatteringGgx)
    {
        return Status::InvalidDescription;
    }
    if (d.VisibleNormalProposal != ReferenceVisibleNormalProposal::DiskWarp &&
        d.VisibleNormalProposal != ReferenceVisibleNormalProposal::SphericalCap)
    {
        return Status::InvalidDescription;
    }
    if (math::IsFinite(d.OpticalWavelengthWorld) == false || d.OpticalWavelengthWorld < 0 ||
        (d.OpticalWavelengthWorld > 0 &&
         d.OpticalWavelengthWorld < static_cast<float32>(LUDUS_WAVE_CONNECTION_MIN_WAVELENGTH_WORLD)) ||
        (d.OpticalWavelengthWorld > 0 && d.LightSampling != ReferenceLightSampling::UniformArea))
    {
        return Status::InvalidDescription;
    }
    if ((d.OpticalConnection != ReferenceOpticalConnection::AngularSpectrum &&
         d.OpticalConnection != ReferenceOpticalConnection::UtdEdgeDiffraction &&
         d.OpticalConnection != ReferenceOpticalConnection::FraunhoferEdgeDiffraction &&
         d.OpticalConnection != ReferenceOpticalConnection::UtdMultipleEdgeDiffraction) ||
        (d.OpticalConnection != ReferenceOpticalConnection::AngularSpectrum && d.OpticalWavelengthWorld == 0))
    {
        return Status::InvalidDescription;
    }
    if ((d.OpticalSpectrum != ReferenceOpticalSpectrum::Monochromatic &&
         d.OpticalSpectrum != ReferenceOpticalSpectrum::Visible) ||
        (d.OpticalSpectrum == ReferenceOpticalSpectrum::Visible && d.OpticalWavelengthWorld == 0))
    {
        return Status::InvalidDescription;
    }
    const bool hasLightSubpaths = d.OpticalPathSampling == ReferenceOpticalPathSampling::BidirectionalLightSubpaths;
    if ((d.OpticalPathSampling != ReferenceOpticalPathSampling::CameraSubpaths &&
         d.OpticalPathSampling != ReferenceOpticalPathSampling::Bidirectional && hasLightSubpaths == false) ||
        (d.OpticalPathSampling != ReferenceOpticalPathSampling::CameraSubpaths && d.OpticalWavelengthWorld == 0) ||
        (hasLightSubpaths == true && d.OpticalPolarization == ReferenceOpticalPolarization::Polarimetric))
    {
        return Status::InvalidDescription;
    }
    if ((d.OpticalLightSampling != ReferenceOpticalLightSampling::Classical &&
         d.OpticalLightSampling != ReferenceOpticalLightSampling::WaveTerms) ||
        (d.OpticalLightSampling == ReferenceOpticalLightSampling::WaveTerms && d.OpticalWavelengthWorld == 0))
    {
        return Status::InvalidDescription;
    }
    const bool isPolarimetric = d.OpticalPolarization == ReferenceOpticalPolarization::Polarimetric;
    const auto isPolarizerAxisValid = [](math::Vector3 axisWorld) noexcept {
        math::Vector3 unitWorld;
        return math::TryNormalize(axisWorld, unitWorld) == math::MathStatus::Success;
    };
    if ((d.OpticalPolarization != ReferenceOpticalPolarization::Scalar && isPolarimetric == false) ||
        (isPolarimetric == true && d.OpticalWavelengthWorld == 0) ||
        ((d.HasOpticalAnalyzer == true || d.HasOpticalLightPolarizer == true) && isPolarimetric == false) ||
        (d.HasOpticalAnalyzer == true && isPolarizerAxisValid(d.OpticalAnalyzerAxisWorld) == false) ||
        (d.HasOpticalLightPolarizer == true && isPolarizerAxisValid(d.OpticalLightPolarizerAxisWorld) == false) ||
        internal::IsWaveEllipticityValid(d.OpticalAnalyzerEllipticity) == false ||
        internal::IsWaveEllipticityValid(d.OpticalLightPolarizerEllipticity) == false)
    {
        return Status::InvalidDescription;
    }
    const bool isConductingEdge = d.OpticalEdgeBoundary == ReferenceOpticalEdgeBoundary::Conducting;
    if ((d.OpticalEdgeBoundary != ReferenceOpticalEdgeBoundary::Absorbing && isConductingEdge == false) ||
        (isConductingEdge == true && (d.OpticalWavelengthWorld == 0 || hasLightSubpaths == true ||
                                      (d.OpticalConnection != ReferenceOpticalConnection::UtdEdgeDiffraction &&
                                       d.OpticalConnection != ReferenceOpticalConnection::UtdMultipleEdgeDiffraction))))
    {
        return Status::InvalidDescription;
    }
    const auto isPlateIndexValid = [](float32 index) noexcept { return math::IsFinite(index) == true && index >= 1; };
    if (d.HasOpticalPlate == true &&
        (isPolarimetric == false || isPolarizerAxisValid(d.OpticalPlateNormalWorld) == false ||
         isPolarizerAxisValid(d.OpticalPlateAxisWorld) == false ||
         isPlateIndexValid(d.OpticalPlateOrdinaryIndex) == false ||
         isPlateIndexValid(d.OpticalPlateExtraordinaryIndex) == false ||
         math::IsFinite(d.OpticalPlateThicknessWorld) == false || d.OpticalPlateThicknessWorld < 0))
    {
        return Status::InvalidDescription;
    }
    if (d.MediumOrNull != nullptr)
    {
        const Status medium = internal::ValidateReferenceMedium(*d.MediumOrNull);
        if (medium != Status::Ready)
        {
            return medium;
        }
    }
    const Status normalized = NormalizeDirectLights(d.Lights, d.LightCount, lights);
    if (normalized != Status::Ready)
    {
        return normalized;
    }
    // The distant-coherence model is paraxial: a declared width below the optical wavelength spreads directions by more
    // than 1 / (2 pi) radians (render-graph-authoring.md, "Distant and environment emission").
    if (d.OpticalWavelengthWorld > 0)
    {
        const bool isEnvironmentNarrow =
            d.EnvironmentCoherenceWidthMeters > 0 && d.EnvironmentCoherenceWidthMeters < d.OpticalWavelengthWorld;
        bool isLightNarrow = false;
        for (usize i = 0; i < lights.Count; ++i)
        {
            const float32 widthMeters = lights.Lights[i].CoherenceWidthMeters;
            isLightNarrow |= widthMeters > 0 && widthMeters < d.OpticalWavelengthWorld;
        }
        if (isEnvironmentNarrow == true || isLightNarrow == true)
        {
            return Status::InvalidDescription;
        }
    }
    return Status::Ready;
}
void Put32(uint8* output, uint32 value) noexcept
{
    static_cast<void>(foundation::TryWriteLittleEndian(value, {output, 4}));
}
void Put64(uint8* output, uint64 value) noexcept
{
    static_cast<void>(foundation::TryWriteLittleEndian(value, {output, 8}));
}
void PutFloat(uint8* output, float32 value) noexcept
{
    uint32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    Put32(output, bits);
}
/// Largest fingerprint bytes of a medium with `corners` boundary corners: count, absorption, scattering, phase and
/// corners; zero for vacuum.
constexpr usize GetMediumFingerprintBoundBytes(usize corners) noexcept
{
    return corners == 0 ? 0 : 2 * sizeof(uint32) + (corners + 2) * FINGERPRINT_VECTOR_BYTES;
}
/// Whether `medium`'s fingerprint names its phase: a scattering medium whose phase is not the isotropic default.
bool HasMediumPhaseFingerprint(const internal::ReferenceMediumData& medium) noexcept
{
    return internal::IsReferenceMediumScattering(medium) == true &&
           medium.Phase != internal::WavePhaseModel::Depolarizing;
}
/// Fingerprint bytes of `medium`: count, absorption, the scattering of a scattering medium, a non-default phase, and
/// corners; zero for vacuum.
usize GetMediumFingerprintBytes(const internal::ReferenceMediumData& medium) noexcept
{
    const usize corners = medium.CornersWorld.GetSize();
    const usize coefficients = internal::IsReferenceMediumScattering(medium) == true ? 2 : 1;
    const usize phase = HasMediumPhaseFingerprint(medium) == true ? sizeof(uint32) : 0;
    return corners == 0 ? 0 : sizeof(uint32) + phase + (corners + coefficients) * FINGERPRINT_VECTOR_BYTES;
}
constexpr usize GetReferenceSkyFingerprintBytes(const internal::ReferenceSky& sky) noexcept
{
    return sky.IsEnabled() == true ? sizeof(uint32) + sky.Words.GetSize() * (FINGERPRINT_VECTOR_BYTES + sizeof(float32))
                                   : 0;
}
bool ReferenceFingerprint(ReferenceJob& inoutJob, usize budget, SceneShaderDiagnostics* diagnosticsOrNull) noexcept
{
    // One bounded cold scratch stream, serialized without padding or host byte order.
    // Hashes are diagnostics; exact retained identities/parameters control resets.
    const usize triangleBytes = inoutJob.Scene.Triangles.GetSize() * FINGERPRINT_TRIANGLE_BYTES;
    usize bytes =
        triangleBytes + inoutJob.Scene.InstanceCount * FINGERPRINT_INSTANCE_BYTES +
        inoutJob.Description.LightCount * FINGERPRINT_LIGHT_BYTES +
        GetLightDiskFingerprintBytes(inoutJob.Lights, inoutJob.Description.LightCount) +
        GetLightCoherenceFingerprintBytes(inoutJob.Lights, inoutJob.Description.LightCount) +
        GetEnvironmentCoherenceFingerprintBytes(inoutJob.Description.EnvironmentCoherenceWidthMeters) +
        (inoutJob.LuminaireCount != 0 ? sizeof(uint32) + inoutJob.LuminaireCount * FINGERPRINT_LUMINAIRE_BYTES : 0) +
        (inoutJob.AnalyticSurfaces.IsEmpty() == false
             ? sizeof(uint32) + inoutJob.AnalyticSurfaces.GetSize() * FINGERPRINT_ANALYTIC_BYTES
             : 0) +
        GetMaskFingerprintBytes(inoutJob.AnalyticSurfaces) +
        (inoutJob.VoxelWords.GetSize() + inoutJob.FieldWords.GetSize()) * sizeof(math::Vector4) +
        FINGERPRINT_ENVIRONMENT_BYTES +
        (inoutJob.EnvironmentOrNull != nullptr ? 2 * sizeof(uint64) + 2 * sizeof(uint32) : 0) +
        GetMediumFingerprintBytes(inoutJob.Medium) + GetReferenceSkyFingerprintBytes(inoutJob.Sky);
    for (usize i = 0; i < inoutJob.Scene.InstanceCount; ++i)
    {
        if (inoutJob.Scene.Instances[i].Surface->Bsdf.Scattering.Model !=
            content::scene_format::MaterialModel::MetallicRoughness)
        {
            bytes += sizeof(uint32) + content::scene_format::MATERIAL_SCATTERING_FLOATS * sizeof(float32);
        }
        if (inoutJob.Scene.Instances[i].Surface->Bsdf.Scattering.IndexSpectrum !=
            content::scene_format::ConductorSpectrum::None)
        {
            bytes += sizeof(uint32);
        }
        if (inoutJob.Scene.Instances[i].Surface->Bsdf.Scattering.Model == content::scene_format::MaterialModel::Program)
        {
            bytes += FINGERPRINT_PROGRAM_BYTES;
        }
        if (inoutJob.Scene.Instances[i].Surface->HasSurfaceMap == true)
        {
            bytes += FINGERPRINT_SURFACE_MAP_BYTES;
        }
        if (internal::HasReferenceSubsurface(*inoutJob.Scene.Instances[i].Surface) == true)
        {
            bytes += FINGERPRINT_SUBSURFACE_BYTES;
        }
    }
    if (bytes > budget)
    {
        static_cast<void>(internal::RejectSceneMemory(diagnosticsOrNull, SceneMemoryBudget::CpuScratch, bytes, budget));
        return false;
    }
    Array<uint8> stream;
    if (stream.TryResize(bytes) == false)
    {
        return false;
    }
    usize offset = 0;
    const auto word = [&stream, &offset](uint32 value) noexcept {
        Put32(stream.GetData() + offset, value);
        offset += 4;
    };
    const auto scalar = [&stream, &offset](float32 value) noexcept {
        PutFloat(stream.GetData() + offset, value);
        offset += 4;
    };
    const auto vector = [&scalar](math::Vector3 value) noexcept {
        scalar(value.X);
        scalar(value.Y);
        scalar(value.Z);
    };
    for (const ReferenceTriangle& triangle : inoutJob.Scene.Triangles)
    {
        for (auto p : triangle.Positions)
        {
            vector(p);
        }
        for (auto n : triangle.Normals)
        {
            vector(n);
        }
        for (auto uv : triangle.Uvs)
        {
            scalar(uv.X);
            scalar(uv.Y);
        }
        vector(triangle.GeometricNormal);
        vector(triangle.Error);
        scalar(triangle.Area);
        word(triangle.Instance);
        word(triangle.Primitive);
        for (usize corner = 0; corner < 3; ++corner)
        {
            vector({triangle.Tangents[corner].X, triangle.Tangents[corner].Y, triangle.Tangents[corner].Z});
            scalar(triangle.Tangents[corner].W);
            vector({triangle.Colors[corner].X, triangle.Colors[corner].Y, triangle.Colors[corner].Z});
            scalar(triangle.Colors[corner].W);
        }
    }
    for (usize i = 0; i < inoutJob.Scene.InstanceCount; ++i)
    {
        const internal::ReferenceInstance& instance = inoutJob.Scene.Instances[i];
        const auto& surface = *instance.Surface;
        Put64(stream.GetData() + offset, instance.SourceId);
        offset += 8;
        vector(surface.Bsdf.BaseColor);
        scalar(surface.Bsdf.Metallic);
        scalar(surface.Bsdf.Roughness);
        // Legacy fingerprints stay stable; typed models extend the declared integral.
        if (surface.Bsdf.Scattering.Model != content::scene_format::MaterialModel::MetallicRoughness)
        {
            word(static_cast<uint32>(surface.Bsdf.Scattering.Model));
            for (const float32 value : surface.Bsdf.Scattering.Eta)
            {
                scalar(value);
            }
            for (const float32 value : surface.Bsdf.Scattering.K)
            {
                scalar(value);
            }
            scalar(surface.Bsdf.Scattering.AlphaU);
            scalar(surface.Bsdf.Scattering.AlphaV);
            scalar(surface.Bsdf.Scattering.CoatingEta);
            scalar(surface.Bsdf.Scattering.CoatingThickness);
            // RGB-authored conductors keep their fingerprints; a measured spectrum extends the integral.
            if (surface.Bsdf.Scattering.IndexSpectrum != content::scene_format::ConductorSpectrum::None)
            {
                word(static_cast<uint32>(surface.Bsdf.Scattering.IndexSpectrum));
            }
        }
        if (surface.Bsdf.Scattering.Model == content::scene_format::MaterialModel::Program)
        {
            AppendMaterialProgramFingerprint(surface.Program, word, scalar);
        }
        vector(surface.Emission);
        scalar(surface.Tint.W);
        scalar(surface.UvTransform.X);
        scalar(surface.UvTransform.Y);
        scalar(surface.UvTransform.Z);
        scalar(surface.UvTransform.W);
        scalar(surface.AlphaCutoff);
        word(static_cast<uint32>(surface.Alpha));
        word(surface.AreAuthoredInputsEnabled ? 1U : 0U);
        word(surface.MaterialUvSet);
        word(surface.HasEmissionMap ? 1U : 0U);
        word(surface.IsEmissionTwoSided == true ? 1U : 0U);
        word(instance.EmissionMap.Width);
        word(instance.EmissionMap.Height);
        word(static_cast<uint32>(instance.EmissionMap.Format));
        Put64(stream.GetData() + offset, instance.EmissionMap.RowPitch);
        offset += sizeof(uint64);
        const foundation::Fingerprint128 emissionFingerprint =
            foundation::StableFingerprint128({instance.EmissionMap.Bytes, instance.EmissionMap.Size});
        Put64(stream.GetData() + offset, emissionFingerprint.Low);
        offset += sizeof(uint64);
        Put64(stream.GetData() + offset, emissionFingerprint.High);
        offset += sizeof(uint64);
        word(static_cast<uint32>(surface.Sampler.Filter));
        word(static_cast<uint32>(surface.Sampler.U));
        word(static_cast<uint32>(surface.Sampler.V));
        word(static_cast<uint32>(instance.Texture.Format));
        word(instance.Texture.Width);
        word(instance.Texture.Height);
        Put64(stream.GetData() + offset, instance.Texture.RowPitch);
        offset += 8;
        const auto textureFingerprint =
            foundation::StableFingerprint128({instance.Texture.Bytes, instance.Texture.Size});
        Put64(stream.GetData() + offset, textureFingerprint.Low);
        offset += 8;
        Put64(stream.GetData() + offset, textureFingerprint.High);
        offset += 8;
        if (surface.HasSurfaceMap)
        {
            word(FINGERPRINT_SURFACE_MAP_TAG);
            scalar(surface.NormalScale);
            word(static_cast<uint32>(instance.SurfaceMap.Format));
            word(instance.SurfaceMap.Width);
            word(instance.SurfaceMap.Height);
            Put64(stream.GetData() + offset, instance.SurfaceMap.RowPitch);
            offset += 8;
            const foundation::Fingerprint128 fingerprint =
                foundation::StableFingerprint128({instance.SurfaceMap.Bytes, instance.SurfaceMap.Size});
            Put64(stream.GetData() + offset, fingerprint.Low);
            offset += 8;
            Put64(stream.GetData() + offset, fingerprint.High);
            offset += 8;
            word(0);
        }
        if (internal::HasReferenceSubsurface(surface) == true)
        {
            word(FINGERPRINT_SUBSURFACE_TAG);
            vector(surface.SubsurfaceDistanceWorld);
        }
    }
    for (usize i = 0; i < inoutJob.Description.LightCount; ++i)
    {
        const DirectLight& light = inoutJob.Lights[i];
        Put64(stream.GetData() + offset, light.SourceId);
        offset += 8;
        word(static_cast<uint32>(light.Kind));
        vector(light.Color);
        scalar(light.Intensity);
        vector(light.Position);
        vector(light.Direction);
        scalar(light.Range);
        scalar(light.InnerCos);
        scalar(light.OuterCos);
        // A delta light keeps its existing identity bytes.
        if (light.AngularRadiusRadians != 0)
        {
            scalar(light.AngularRadiusRadians);
        }
        if (light.CoherenceWidthMeters != 0)
        {
            scalar(light.CoherenceWidthMeters);
        }
    }
    if (inoutJob.LuminaireCount != 0)
    {
        word(inoutJob.LuminaireCount);
    }
    for (usize i = 0; i < inoutJob.LuminaireCount; ++i)
    {
        const PanelLuminaire& luminaire = inoutJob.Luminaires[i];
        Put64(stream.GetData() + offset, luminaire.SourceId);
        offset += sizeof(uint64);
        vector(luminaire.CenterWorld);
        vector(luminaire.TangentWorld);
        vector(luminaire.BitangentWorld);
        scalar(luminaire.HalfExtentWorld);
        scalar(luminaire.RadianceScale);
        scalar(luminaire.BeamWidth);
        scalar(luminaire.BeamSteering);
        scalar(luminaire.BeamSpread);
        scalar(luminaire.BeamTwist);
    }
    if (inoutJob.AnalyticSurfaces.IsEmpty() == false)
    {
        word(static_cast<uint32>(inoutJob.AnalyticSurfaces.GetSize()));
    }
    for (const internal::ReferenceAnalyticSurface& analytic : inoutJob.AnalyticSurfaces)
    {
        Put64(stream.GetData() + offset, analytic.Surface.SourceId);
        offset += sizeof(uint64);
        word(static_cast<uint32>(analytic.Surface.Kind));
        word(analytic.SurfaceIndex);
        for (const math::Vector3 column : analytic.Surface.ShapeToWorld.Columns)
        {
            vector(column);
        }
        vector(analytic.Surface.ShapeToWorld.Translation);
        if (analytic.Surface.Kind == AnalyticSurfaceKind::PlanarMask)
        {
            const PlanarMask& mask = analytic.Surface.Mask;
            if (mask.SegmentCount != 0)
            {
                word(mask.SegmentCount);
                word(mask.IsOccupiedAtInfinity == true ? FINGERPRINT_PERFORATED_PLANE : FINGERPRINT_FINITE_PLATE);
                for (uint32 index = 0; index < mask.SegmentCount; ++index)
                {
                    const content::scene_format::PlanarMaskSegment& edge = mask.Segments[index];
                    scalar(edge.BeginU);
                    scalar(edge.BeginV);
                    scalar(edge.EndU);
                    scalar(edge.EndV);
                }
                continue;
            }
            const content::scene_format::PlanarMaskBoundaries boundaries =
                content::scene_format::GetPlanarMaskBoundaries(analytic.Surface.Mask);
            word(boundaries.Count);
            word(boundaries.IsOpenBelow == true ? 1 : 0);
            for (uint32 index = 0; index < boundaries.Count; ++index)
            {
                scalar(boundaries.ValuesLocal[index]);
            }
        }
    }
    for (const Array<math::Vector4>* const words : {&inoutJob.VoxelWords, &inoutJob.FieldWords})
    {
        for (const math::Vector4 packed : *words)
        {
            scalar(packed.X);
            scalar(packed.Y);
            scalar(packed.Z);
            scalar(packed.W);
        }
    }
    vector(inoutJob.Description.Environment);
    if (inoutJob.Description.EnvironmentCoherenceWidthMeters != 0)
    {
        scalar(inoutJob.Description.EnvironmentCoherenceWidthMeters);
    }
    if (inoutJob.EnvironmentOrNull != nullptr)
    {
        Put64(stream.GetData() + offset, inoutJob.EnvironmentOrNull->FingerprintLow);
        offset += sizeof(uint64);
        Put64(stream.GetData() + offset, inoutJob.EnvironmentOrNull->FingerprintHigh);
        offset += sizeof(uint64);
        word(inoutJob.EnvironmentOrNull->Width);
        word(inoutJob.EnvironmentOrNull->Height);
    }
    // Vacuum keeps earlier fingerprints; a medium extends the declared scene.
    if (internal::HasReferenceMedium(inoutJob.Medium) == true)
    {
        word(static_cast<uint32>(inoutJob.Medium.CornersWorld.GetSize()));
        vector(inoutJob.Medium.AbsorptionPerWorld);
        // An absorbing medium keeps its earlier fingerprint; scattering extends it.
        if (internal::IsReferenceMediumScattering(inoutJob.Medium) == true)
        {
            vector(inoutJob.Medium.ScatteringPerWorld);
        }
        if (HasMediumPhaseFingerprint(inoutJob.Medium) == true)
        {
            word(static_cast<uint32>(inoutJob.Medium.Phase));
        }
        for (const math::Vector3 corner : inoutJob.Medium.CornersWorld)
        {
            vector(corner);
        }
    }
    if (inoutJob.Sky.IsEnabled() == true)
    {
        word(LUDUS_REFERENCE_SKY_WORDS);
        for (const math::Vector4 value : inoutJob.Sky.Words)
        {
            vector({value.X, value.Y, value.Z});
            scalar(value.W);
        }
    }
    if (offset != bytes)
    {
        return false;
    }
    const foundation::Fingerprint128 fingerprint = foundation::StableFingerprint128({stream.GetData(), offset});
    inoutJob.Scene.FingerprintLow = fingerprint.Low;
    inoutJob.Scene.FingerprintHigh = fingerprint.High;
    if (inoutJob.StrandScene.Spans.IsEmpty() == false)
    {
        const Array<ReferenceStrandSpan>& spans = inoutJob.StrandScene.Spans;
        const uint8* packedSpans = reinterpret_cast<const uint8*>(spans.GetData());
        const foundation::Fingerprint128 geometry =
            foundation::StableFingerprint128({packedSpans, spans.GetSize() * sizeof(ReferenceStrandSpan)});
        constexpr usize PAIR_BYTES = 2 * sizeof(uint64);
        constexpr usize MATERIAL_SCALARS = 11;
        constexpr usize STRAND_SIGNATURE_BYTES = 2 * PAIR_BYTES + MATERIAL_SCALARS * sizeof(float32);
        StaticArray<uint8, STRAND_SIGNATURE_BYTES> signature;
        usize at = 0;
        for (const uint64 value : {fingerprint.Low, fingerprint.High, geometry.Low, geometry.High})
        {
            Put64(signature.GetData() + at, value);
            at += sizeof(value);
        }
        const internal::ReferenceFiberParameters& material = inoutJob.StrandMaterial;
        for (const float32 value : {material.Absorption.X,
                                    material.Absorption.Y,
                                    material.Absorption.Z,
                                    material.Index,
                                    material.Variance,
                                    material.AzimuthalScale,
                                    material.TiltRadians,
                                    inoutJob.StrandBacklightDirectionWorld.X,
                                    inoutJob.StrandBacklightDirectionWorld.Y,
                                    inoutJob.StrandBacklightDirectionWorld.Z,
                                    inoutJob.ShouldGroupByStrand == true ? 1.0F : 0.0F})
        {
            PutFloat(signature.GetData() + at, value);
            at += sizeof(value);
        }
        const foundation::Fingerprint128 combined = foundation::StableFingerprint128({signature.GetData(), at});
        inoutJob.Scene.FingerprintLow = combined.Low;
        inoutJob.Scene.FingerprintHigh = combined.High;
    }
    return true;
}
} // namespace
usize Renderer::State::RemainingReferenceRayBytes(Status& status) noexcept
{
    if (Reference->Options.Traversal != ReferenceTraversal::NativeQueries)
    {
        status = Status::Ready;
        return 0;
    }
    rhi::RayResourceStats stats;
    status = rhi::GetRayResourceStats(Device, stats);
    if (status != Status::Ready)
    {
        return 0;
    }
    const auto budget = Reference->Options.RayByteBudget;
    const usize query =
        usize(Reference->Options.TilePixels) * 2 * (sizeof(rhi::RayInput) + sizeof(rhi::RayResult)) + 16;
    if (stats.ResidentBytes > budget || stats.BuildScratchBytes > budget - stats.ResidentBytes ||
        query > budget - stats.ResidentBytes - stats.BuildScratchBytes)
    {
        status = Status::CapacityExceeded;
        return 0;
    }
    return budget - stats.ResidentBytes - stats.BuildScratchBytes - query;
}
Status Renderer::State::PrepareReferenceMesh(const MeshDescription& input,
                                             const internal::Vertex* vertices,
                                             core::UniquePtr<internal::ReferenceMeshData>& output) noexcept
{
    for (usize i = 0; i < input.VertexCount; ++i)
    {
        const auto p = vertices[i].Position;
        const auto uv = vertices[i].Uv;
        if (math::Abs(p.X) > 1000000 || math::Abs(p.Y) > 1000000 || math::Abs(p.Z) > 1000000 ||
            math::Abs(uv.X) > 1000000 || math::Abs(uv.Y) > 1000000)
        {
            return Status::Unsupported;
        }
    }
    const usize bytesPerVertex = sizeof(math::Vector3) * 2 + sizeof(math::Vector2) * 2 + sizeof(math::Vector4) * 2;
    const auto remaining = Reference->Options.CpuByteBudget - Reference->CpuBytes;
    if (input.VertexCount > remaining / bytesPerVertex)
    {
        return Status::CapacityExceeded;
    }
    const auto vertexBytes = input.VertexCount * bytesPerVertex;
    if (input.IndexCount > (remaining - vertexBytes) / sizeof(uint32) ||
        sizeof(internal::ReferenceMeshData) > remaining - vertexBytes - input.IndexCount * sizeof(uint32))
    {
        return Status::CapacityExceeded;
    }
    auto* allocation = new (std::nothrow) internal::ReferenceMeshData;
    if (allocation == nullptr)
    {
        return Status::OutOfMemory;
    }
    core::UniquePtr<internal::ReferenceMeshData> data(allocation);
    data->Device = Device;
    if (data->Positions.TryResize(input.VertexCount) == false || data->Normals.TryResize(input.VertexCount) == false ||
        data->MaterialUvs1.TryResize(input.VertexCount) == false ||
        data->Tangents.TryResize(input.VertexCount) == false || data->Colors.TryResize(input.VertexCount) == false ||
        data->Uvs.TryResize(input.VertexCount) == false ||
        data->Indices.TryAddRange({input.Indices, input.IndexCount}) == false)
    {
        return Status::OutOfMemory;
    }
    for (usize i = 0; i < input.VertexCount; ++i)
    {
        data->Positions[i] = vertices[i].Position;
        data->Normals[i] = vertices[i].Normal;
        data->Uvs[i] = vertices[i].Uv;
        data->MaterialUvs1[i] = vertices[i].MaterialUv1;
        data->Tangents[i] = vertices[i].Tangent;
        data->Colors[i] = vertices[i].Color;
    }
    data->CpuBytes = sizeof(internal::ReferenceMeshData) + vertexBytes + input.IndexCount * sizeof(uint32);
    data->NativeStatus = Status::Ready;
    if (Reference->Options.Traversal == ReferenceTraversal::NativeQueries)
    {
        Status status = Status::Ready;
        const auto budget = RemainingReferenceRayBytes(status);
        if (status != Status::Ready)
        {
            return status;
        }
        const rhi::RayGeometryDescription description{data->Positions.GetData(),
                                                      input.VertexCount,
                                                      data->Indices.GetData(),
                                                      input.IndexCount,
                                                      data->Uvs.GetData(),
                                                      budget};
        data->NativeStatus = rhi::CreateRayGeometry(Device, description, data->Geometry);
        if (Accepted(data->NativeStatus) == false)
        {
            return data->NativeStatus;
        }
        constexpr char GEOMETRY_NAME[] = "Reference/Geometry";
        static_cast<void>(rhi::SetDebugName(Device, data->Geometry, {GEOMETRY_NAME, sizeof(GEOMETRY_NAME) - 1}));
    }
    output = core::Move(data);
    return Status::Ready;
}
Status Renderer::State::PrepareReferenceSurface(const MaterialDescription& surface,
                                                const LitMaterialDescription* lighting,
                                                core::UniquePtr<internal::ReferenceSurfaceData>& output) noexcept
{
    if (lighting == nullptr)
    {
        return Status::Ready;
    }
    const auto uv = surface.UvTransform;
    if (math::Abs(uv.X) > 1000000 || math::Abs(uv.Y) > 1000000 || math::Abs(uv.Z) > 1000000 ||
        math::Abs(uv.W) > 1000000)
    {
        return Status::Unsupported;
    }
    if (sizeof(internal::ReferenceSurfaceData) > Reference->Options.CpuByteBudget - Reference->CpuBytes)
    {
        return Status::CapacityExceeded;
    }
    auto* data = new (std::nothrow) internal::ReferenceSurfaceData;
    if (data == nullptr)
    {
        return Status::OutOfMemory;
    }
    data->Bsdf = {{surface.Tint.X, surface.Tint.Y, surface.Tint.Z}, lighting->Metallic, lighting->Roughness};
    // A hair card's strand highlight is a raster technique; reference evaluators shade its surface lobes.
    data->Bsdf.Scattering = content::scene_format::GetSurfaceReflectionScattering(lighting->Scattering);
    // A skin material's surface lobes are those of the metallic/roughness dielectric; its scattering distance drives
    // the CPU oracle's and GPU-compute subsurface transport (reference_subsurface.h).
    if (lighting->Scattering.Model == content::scene_format::MaterialModel::Skin)
    {
        data->SubsurfaceDistanceWorld = {lighting->Scattering.K[0],
                                         lighting->Scattering.K[1],
                                         lighting->Scattering.K[2]};
    }
    data->Program = lighting->Program;
    data->Tint = surface.Tint;
    data->UvTransform = surface.UvTransform;
    data->Sampler = surface.Sampler;
    data->Alpha = surface.Alpha;
    data->AlphaCutoff = surface.AlphaCutoff;
    data->Emission = lighting->Emission;
    data->IsEmissionTwoSided = lighting->IsEmissionTwoSided;
    data->HasTexture = rhi::IsNull(surface.Texture) == false;
    data->HasSurfaceMap = rhi::IsNull(lighting->SurfaceMap) == false;
    data->HasEmissionMap = rhi::IsNull(lighting->EmissionMap) == false;
    data->AreAuthoredInputsEnabled = lighting->AreAuthoredInputsEnabled;
    data->MaterialUvSet = lighting->MaterialUvSet;
    data->NormalScale = lighting->NormalScale;
    output.Reset(data);
    return Status::Ready;
}
void Renderer::State::DropReferenceCapture(usize index) noexcept
{
    auto& record = Reference->Captures[index];
    if (record.Used == false)
    {
        return;
    }
    const auto snapshot = record.SnapshotSlot;
    Reference->CpuBytes -= record.Job->Info.CpuBytes;
    Reference->GpuBytes -= GetReferenceGpuBytes(*record.Job);
    record.Job.Reset();
    record.Used = record.Owned = false;
    ++record.Generation;
    --SnapshotRecords[snapshot].References;
    DropSnapshot(snapshot);
}
void Renderer::State::ClearReference() noexcept
{
    if (Reference.Get() == nullptr)
    {
        return;
    }
    for (usize i = 0; i < 4; ++i)
    {
        DropReferenceCapture(i);
    }
    for (auto& mesh : MeshRecords)
    {
        mesh.Reference.Reset();
    }
    for (auto& material : Materials)
    {
        material.Reference.Reset();
    }
    static_cast<void>(rhi::Destroy(Device, Reference->Program));
    internal::DestroyReferenceComputePipelines(Device, Reference->Compute);
    Reference.Reset();
}
Status Renderer::EnableReferenceRendering(const rhi::ShaderDescription& shader,
                                          const ReferenceRenderingOptions& options) noexcept
{
    if (mState.Get() == nullptr || mState->Setup != Status::Ready)
    {
        return Status::NotReady;
    }
    if (mState->Reference)
    {
        return Status::InvalidState;
    }
    for (const auto& mesh : mState->MeshRecords)
    {
        if (mesh.Used)
        {
            return Status::InvalidState;
        }
    }
    for (const auto& material : mState->Materials)
    {
        if (material.Used)
        {
            return Status::InvalidState;
        }
    }
    if (static_cast<uint8>(options.Traversal) > 1 || options.TilePixels == 0 || options.TilePixels > 2048 ||
        options.CpuByteBudget < sizeof(internal::ReferenceState))
    {
        return Status::InvalidDescription;
    }
    const Status admission = RendererAdmission(mState->Device);
    if (admission != Status::Ready)
    {
        return admission;
    }
    if (options.Traversal == ReferenceTraversal::NativeQueries)
    {
        rhi::RayCapabilities caps;
        const auto status = rhi::GetRayCapabilities(mState->Device, caps);
        if (status != Status::Ready)
        {
            return status;
        }
        if (options.RayByteBudget == 0 || usize(options.TilePixels) * 2 > caps.MaxRays)
        {
            return Status::InvalidDescription;
        }
    }
    auto* allocation = new (std::nothrow) internal::ReferenceState;
    if (allocation == nullptr)
    {
        return Status::OutOfMemory;
    }
    core::UniquePtr<internal::ReferenceState> state(allocation);
    state->Options = options;
    state->CpuBytes = sizeof(internal::ReferenceState);
    if (options.Traversal == ReferenceTraversal::NativeQueries)
    {
        const auto status = rhi::CreateRayQueryProgram(mState->Device, shader, state->Program);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    mState->Reference = core::Move(state);
    return Status::Ready;
}
Status Renderer::EnableReferenceRendering(const rhi::RasterShaderDescription& trace,
                                          const rhi::RasterShaderDescription& reduce,
                                          const ReferenceRenderingOptions& options) noexcept
{
    return enableReferenceCompute(trace, nullptr, reduce, options);
}
Status Renderer::EnableReferenceRendering(const rhi::RasterShaderDescription& trace,
                                          const rhi::RasterShaderDescription& opticalTrace,
                                          const rhi::RasterShaderDescription& reduce,
                                          const ReferenceRenderingOptions& options) noexcept
{
    return enableReferenceCompute(trace, &opticalTrace, reduce, options);
}
Status Renderer::enableReferenceCompute(const rhi::RasterShaderDescription& trace,
                                        const rhi::RasterShaderDescription* opticalTraceOrNull,
                                        const rhi::RasterShaderDescription& reduce,
                                        const ReferenceRenderingOptions& options) noexcept
{
    if (mState.Get() == nullptr || mState->Setup != Status::Ready)
    {
        return Status::NotReady;
    }
    if (mState->Reference)
    {
        return Status::InvalidState;
    }
    for (const State::MeshRecord& mesh : mState->MeshRecords)
    {
        if (mesh.Used)
        {
            return Status::InvalidState;
        }
    }
    for (const State::MaterialRecord& material : mState->Materials)
    {
        if (material.Used)
        {
            return Status::InvalidState;
        }
    }
    if (options.Traversal != ReferenceTraversal::GpuCompute || options.TilePixels == 0 ||
        options.TilePixels > MAXIMUM_REFERENCE_TILE_PIXELS ||
        options.CpuByteBudget < sizeof(internal::ReferenceState) || options.GpuByteBudget == 0)
    {
        return Status::InvalidDescription;
    }
    const Status admission = RendererAdmission(mState->Device);
    if (admission != Status::Ready)
    {
        return admission;
    }
    internal::ReferenceState* allocation = new (std::nothrow) internal::ReferenceState;
    if (allocation == nullptr)
    {
        return Status::OutOfMemory;
    }
    core::UniquePtr<internal::ReferenceState> state(allocation);
    state->Options = options;
    state->CpuBytes = sizeof(internal::ReferenceState);
    // The shared LTC and GGX albedo tables are charged once to the budget, before any capture.
    constexpr usize TABLE_BYTES = sizeof(internal::LTC_TABLE) + sizeof(internal::GGX_ALBEDO_TABLE);
    if (options.GpuByteBudget < TABLE_BYTES)
    {
        return Status::CapacityExceeded;
    }
    state->GpuBytes = TABLE_BYTES;
    Status status = internal::CreateReferenceComputePipelines(mState->Device,
                                                              trace,
                                                              opticalTraceOrNull,
                                                              reduce,
                                                              options.HasStrandTrace,
                                                              state->Compute);
    if (status != Status::Ready)
    {
        return status;
    }
    mState->Reference = core::Move(state);
    status = internal::PollReferenceComputePipelines(mState->Device, mState->Reference->Compute);
    if (Accepted(status) == false)
    {
        mState->ClearReference();
        return status;
    }
    return Status::Ready;
}
Status Renderer::DisableReferenceRendering() noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    const Status admission = RendererAdmission(mState->Device);
    if (admission != Status::Ready)
    {
        return admission;
    }
    if (mState->GpuPreview)
    {
        return Status::InvalidState;
    }
    mState->ClearReference();
    return Status::Ready;
}
} // namespace ludus::graphics::renderer

namespace ludus::graphics::renderer
{
Status Renderer::State::BuildReferenceJob(usize snapshotSlot,
                                          const ReferenceCaptureDescription& description,
                                          core::UniquePtr<internal::ReferenceJob>& output,
                                          bool gpuSetup) noexcept
{
    LightSelection lights;
    auto status = ValidateReferenceDescription(description, lights);
    if (status != Status::Ready)
    {
        return status;
    }
    internal::ReferenceSky sky;
    status = internal::PrepareReferenceSky(description, sky);
    if (status != Status::Ready)
    {
        return status;
    }
    if (gpuSetup == true && sky.IsEnabled() == true)
    {
        return Status::Unsupported;
    }
    internal::EnvironmentData* environmentOrNull = Access::GetEnvironment(description.EnvironmentTextureOrNull);
    if (description.EnvironmentTextureOrNull != nullptr)
    {
        if (environmentOrNull == nullptr || rhi::GetStatus(Device, environmentOrNull->Texture) == Status::InvalidHandle)
        {
            return Status::InvalidDescription;
        }
        const Status ready = description.EnvironmentTextureOrNull->GetStatus();
        if (ready != Status::Ready)
        {
            return ready == Status::Pending ? Status::NotReady : ready;
        }
    }
    if (description.OpticalWavelengthWorld > 0 && gpuSetup == false &&
        Reference->Options.Traversal == ReferenceTraversal::NativeQueries)
    {
        return Status::Unsupported;
    }
    // Only the optical kernel evaluates optical connections on the GPU; the geometric kernel compiles none.
    if (description.OpticalWavelengthWorld > 0 && gpuSetup == false &&
        Reference->Options.Traversal == ReferenceTraversal::GpuCompute && Reference->Compute.HasOpticalTrace == false)
    {
        return Status::Unsupported;
    }
    if (description.LightSampling == ReferenceLightSampling::SeparateDirectional &&
        (gpuSetup == true || Reference->Options.Traversal == ReferenceTraversal::NativeQueries))
    {
        return Status::Unsupported;
    }
    // Native queries and the GPU preview have no medium transport, and optical captures have it only for monochromatic
    // camera subpaths with classical light sampling through the angular-spectrum operator, whose connections the
    // medium attenuates along their straight segment (renderer-systems.md, "Polarized medium scattering in optical
    // captures"). There is no fallback.
    const bool isOpticalMediumSupported =
        description.OpticalConnection == ReferenceOpticalConnection::AngularSpectrum &&
        description.OpticalSpectrum == ReferenceOpticalSpectrum::Monochromatic &&
        description.OpticalPathSampling == ReferenceOpticalPathSampling::CameraSubpaths &&
        description.OpticalLightSampling == ReferenceOpticalLightSampling::Classical;
    if (description.MediumOrNull != nullptr &&
        (gpuSetup == true || Reference->Options.Traversal == ReferenceTraversal::NativeQueries ||
         (description.OpticalWavelengthWorld > 0 && isOpticalMediumSupported == false)))
    {
        return Status::Unsupported;
    }
    if (description.ProbeRays.IsEmpty() == false &&
        (gpuSetup == true || Reference->Options.Traversal == ReferenceTraversal::NativeQueries))
    {
        return Status::Unsupported;
    }
    const ReferenceStrandCaptureDescription* strandsOrNull = description.StrandsOrNull;
    if (gpuSetup == false && Reference->Options.Traversal == ReferenceTraversal::GpuCompute &&
        Reference->Options.HasStrandTrace != (strandsOrNull != nullptr))
    {
        return Status::Unsupported;
    }
    if (strandsOrNull != nullptr &&
        (gpuSetup == true || Reference->Options.Traversal == ReferenceTraversal::NativeQueries ||
         description.LightCount != 0 || description.MediumOrNull != nullptr ||
         description.OpticalWavelengthWorld != 0 || description.LightSampling != ReferenceLightSampling::UniformArea ||
         sky.IsEnabled() == true || description.RouletteDepth < description.MaxDepth ||
         description.InfiniteFar == true))
    {
        return Status::Unsupported;
    }
    const usize mediumTriangles =
        description.MediumOrNull != nullptr
            ? description.MediumOrNull->BoundaryCornersWorld.GetSize() / REFERENCE_MEDIUM_TRIANGLE_CORNERS
            : 0;
    const auto& snapshot = SnapshotRecords[snapshotSlot];
    usize triangles = 0;
    usize instances = 0;
    usize emitters = 0;
    usize surfaceMaps = 0;
    usize typedMaterials = 0;
    usize subsurfaceMaterials = 0;
    uint64 subsurfaceTriangles = 0;
    uint64 alphaScalars = 0;
    for (usize i = 0; i < snapshot.Count; ++i)
    {
        const auto& item = snapshot.Items[i];
        if (item.Input.Pass == Layer::Overlay)
        {
            continue;
        }
        if (item.MaterialSlot == NO_MATERIAL || Materials[item.MaterialSlot].Lit == false ||
            Materials[item.MaterialSlot].Reference.Get() == nullptr ||
            MeshRecords[item.MeshSlot].Reference.Get() == nullptr)
        {
            return Status::Unsupported;
        }
        if (Reference->Options.Traversal == ReferenceTraversal::NativeQueries && gpuSetup == false &&
            Materials[item.MaterialSlot].Reference->AreAuthoredInputsEnabled &&
            Materials[item.MaterialSlot].Reference->Alpha == MaterialAlpha::Masked)
        {
            return Status::Unsupported; // Native opacity has no authored per-vertex alpha/UV routing yet.
        }
        const auto& transform = item.Input.Transform;
        for (auto column : transform.Columns)
        {
            if (math::Abs(column.X) > 1000000 || math::Abs(column.Y) > 1000000 || math::Abs(column.Z) > 1000000)
            {
                return Status::Unsupported;
            }
        }
        if (math::Abs(transform.Translation.X) > 1000000 || math::Abs(transform.Translation.Y) > 1000000 ||
            math::Abs(transform.Translation.Z) > 1000000)
        {
            return Status::Unsupported;
        }
        const auto& mesh = *MeshRecords[item.MeshSlot].Reference;
        const auto& material = Materials[item.MaterialSlot];
        const auto count = mesh.Indices.GetSize() / 3;
        if (count > (~uint32{0}) / 2 - triangles)
        {
            return Status::CapacityExceeded;
        }
        triangles += count;
        const auto& emission = material.Reference->Emission;
        if (emission.X > 0 || emission.Y > 0 || emission.Z > 0)
        {
            emitters += count;
        }
        if (material.Reference->HasTexture)
        {
            rhi::TextureCpuContent texture;
            status = rhi::GetTextureCpuContent(Device, material.Texture, description.TextureMip, texture);
            if (status != Status::Ready)
            {
                return status;
            }
            // RT1/GPU preview texel and alpha lookup admit four-channel bytes only.
            // R9's retained R8/RG8 textures remain legal RHI inputs, but are outside
            // this reference surface profile; never index them as RGBA.
            if (texture.Format != rhi::RasterFormat::Rgba8Unorm && texture.Format != rhi::RasterFormat::Rgba8Srgb)
            {
                return Status::Unsupported;
            }
            if (material.Alpha == MaterialAlpha::Masked)
            {
                alphaScalars += uint64(texture.Width) * texture.Height;
            }
        }
        const content::scene_format::MaterialScattering& scattering = material.Reference->Bsdf.Scattering;
        // Wave relay and Mueller propagation assume a smooth deterministic interface.
        if (gpuSetup == false && description.OpticalWavelengthWorld > 0 &&
            scattering.Model == content::scene_format::MaterialModel::Dielectric &&
            scattering.AlphaU >= content::scene_format::LUDUS_SMOOTH_INTERFACE_ALPHA)
        {
            return Status::Unsupported;
        }
        if (scattering.Model != content::scene_format::MaterialModel::MetallicRoughness)
        {
            ++typedMaterials;
        }
        if (internal::HasReferenceSubsurface(*material.Reference) == true)
        {
            ++subsurfaceMaterials;
            subsurfaceTriangles += count;
        }
        if (material.Reference->HasSurfaceMap == true)
        {
            ++surfaceMaps;
            rhi::TextureCpuContent texture;
            status = rhi::GetTextureCpuContent(Device, material.SurfaceTexture, description.TextureMip, texture);
            if (status != Status::Ready)
            {
                return status;
            }
            if (texture.Format != rhi::RasterFormat::Rgba8Unorm)
            {
                return Status::Unsupported;
            }
        }
        ++instances;
    }
    if (strandsOrNull != nullptr && instances != 0)
    {
        return Status::Unsupported;
    }
    // Subsurface transport needs the oracle BVH for its exit probes and estimates the declared integral only with the
    // UniformArea and SeparateDirectional light proposals, in vacuum, without optical connections. GPU preview and
    // render-graph scenes (gpuSetup) shade skin with its surface lobes, as their raster counterparts do.
    const bool hasSubsurface = gpuSetup == false && subsurfaceMaterials != 0;
    if (hasSubsurface == true && (Reference->Options.Traversal == ReferenceTraversal::NativeQueries ||
                                  internal::IsReferenceResampled(description.LightSampling) == true ||
                                  description.OpticalWavelengthWorld > 0 || description.MediumOrNull != nullptr))
    {
        return Status::Unsupported;
    }
    const bool isGpuCompute = gpuSetup == false && Reference->Options.Traversal == ReferenceTraversal::GpuCompute;
    const usize pixels = gpuSetup ? 0 : usize(description.Width) * description.Height;
    const usize tile = gpuSetup || isGpuCompute ? 0 : Reference->Options.TilePixels;
    const bool isMediumScattering =
        description.MediumOrNull != nullptr &&
        (description.MediumOrNull->ScatteringPerWorld.X > 0 || description.MediumOrNull->ScatteringPerWorld.Y > 0 ||
         description.MediumOrNull->ScatteringPerWorld.Z > 0);
    const usize raysPerPath = internal::GetReferenceRaysPerPath(description.LightSampling, isMediumScattering);
    const bool isOracle = gpuSetup || Reference->Options.Traversal != ReferenceTraversal::NativeQueries;
    if (isOracle == false && raysPerPath > 2)
    {
        rhi::RayCapabilities capabilities;
        status = rhi::GetRayCapabilities(Device, capabilities);
        if (status != Status::Ready)
        {
            return status;
        }
        if (tile * raysPerPath > capabilities.MaxRays)
        {
            return Status::Unsupported;
        }
    }
    const uint64 traversalBytes =
        uint64(triangles) * (sizeof(uint32) + (isOracle == true ? 2 * sizeof(internal::ReferenceBvhNode) : 0));
    const uint64 fixedWide =
        sizeof(ReferenceJob) + uint64(instances) * sizeof(internal::ReferenceInstance) +
        uint64(pixels) * sizeof(internal::ReferenceAccumulator) + uint64(tile) * sizeof(internal::ReferencePath) +
        uint64(tile) * raysPerPath * (sizeof(rhi::RayInput) + sizeof(rhi::RayResult)) +
        uint64(triangles) * sizeof(ReferenceTriangle) + traversalBytes + uint64(emitters) * 2 * sizeof(uint32) +
        uint64(mediumTriangles) * REFERENCE_MEDIUM_TRIANGLE_CORNERS * sizeof(math::Vector3) +
        uint64(description.ProbeRays.GetSize()) * sizeof(ReferenceProbeRay);
    const uint64 signatureBytes =
        uint64(triangles) * FINGERPRINT_TRIANGLE_BYTES + uint64(instances) * FINGERPRINT_INSTANCE_BYTES +
        uint64(typedMaterials) *
            (sizeof(uint32) + content::scene_format::MATERIAL_SCATTERING_FLOATS * sizeof(float32)) +
        uint64(surfaceMaps) * FINGERPRINT_SURFACE_MAP_BYTES +
        uint64(subsurfaceMaterials) * FINGERPRINT_SUBSURFACE_BYTES + uint64(lights.Count) * FINGERPRINT_LIGHT_BYTES +
        GetLightDiskFingerprintBytes(lights.Lights, lights.Count) +
        GetLightCoherenceFingerprintBytes(lights.Lights, lights.Count) +
        GetEnvironmentCoherenceFingerprintBytes(description.EnvironmentCoherenceWidthMeters) +
        FINGERPRINT_ENVIRONMENT_BYTES + (environmentOrNull != nullptr ? 2 * sizeof(uint64) + 2 * sizeof(uint32) : 0) +
        GetMediumFingerprintBoundBytes(mediumTriangles * REFERENCE_MEDIUM_TRIANGLE_CORNERS) +
        GetReferenceSkyFingerprintBytes(sky);
    const uint64 nativeSetup =
        isOracle ? 0
                 : uint64(instances) * (sizeof(rhi::RayInstanceDescription) + sizeof(Array<float32>)) +
                       alphaScalars * sizeof(float32);
    const uint64 subsurfaceBytes =
        hasSubsurface == true ? internal::GetReferenceSubsurfaceRegionBytes(triangles, subsurfaceTriangles) : 0;
    const uint64 transientWide = math::Max(
        math::Max(math::Max(signatureBytes, uint64(internal::GetReferenceMediumValidationBytes(mediumTriangles))),
                  math::Max(nativeSetup, isOracle ? uint64(triangles) * sizeof(uint32) : uint64{0})),
        subsurfaceBytes);
    usize fixed = 0;
    usize transient = 0;
    // Bounded source counts fit uint64; convert only at the wasm32 allocation boundary.
    if (foundation::TryIntegerCast(fixedWide, fixed) == false ||
        foundation::TryIntegerCast(transientWide, transient) == false)
    {
        return Status::CapacityExceeded;
    }
    const auto remaining = Reference->Options.CpuByteBudget - Reference->CpuBytes;
    if (fixed > remaining || transient > remaining - fixed)
    {
        return Status::CapacityExceeded;
    }
    auto* allocation = new (std::nothrow) ReferenceJob;
    if (allocation == nullptr)
    {
        return Status::OutOfMemory;
    }
    core::UniquePtr<ReferenceJob> job(allocation);
    job->EnvironmentOrNull = environmentOrNull;
    internal::RetainEnvironment(environmentOrNull);
    job->Device = Device;
    job->Description = description;
    if (job->ProbeRayStorage.TryAddRange(description.ProbeRays) == false)
    {
        return Status::OutOfMemory;
    }
    job->Description.ProbeRays = {job->ProbeRayStorage.GetData(), job->ProbeRayStorage.GetSize()};
    job->Description.EnvironmentTextureOrNull = nullptr;
    job->Description.MediumOrNull = nullptr;
    job->Description.StrandsOrNull = nullptr;
    if (strandsOrNull != nullptr)
    {
        const ReferenceStrandCaptureDescription& strands = *strandsOrNull;
        job->StrandMaterial = {strands.Absorption,
                               strands.Index,
                               strands.Variance,
                               strands.AzimuthalScale,
                               strands.TiltRadians};
        if (strands.Spans.IsEmpty() == true || internal::IsReferenceFiberValid(job->StrandMaterial) == false)
        {
            return Status::InvalidDescription;
        }
        constexpr float32 UNIT_LENGTH_TOLERANCE = 0.00001F;
        const math::Vector3 axisWorld = strands.BacklightDirectionWorld;
        if (math::IsFinite(axisWorld) == false ||
            (axisWorld != math::Vector3{} && math::Abs(math::Length(axisWorld) - 1) > UNIT_LENGTH_TOLERANCE))
        {
            return Status::InvalidDescription;
        }
        job->StrandBacklightDirectionWorld = axisWorld;
        job->ShouldGroupByStrand = strands.ShouldGroupByStrand;
        job->StrandGeometryByteBudget = strands.GeometryByteBudget;
        const usize geometryBudget = math::Min(strands.GeometryByteBudget, remaining - fixed);
        status = internal::BuildReferenceStrandScene(strands.Spans, geometryBudget, job->StrandScene);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    job->Description.AtmosphereBackgroundOrNull = nullptr;
    job->Sky = sky;
    if (description.MediumOrNull != nullptr)
    {
        status = internal::CopyReferenceMedium(*description.MediumOrNull, job->Medium);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    job->Description.Lights = job->Lights;
    job->Description.LightCount = lights.Count;
    for (usize i = 0; i < lights.Count; ++i)
    {
        job->Lights[i] = lights.Lights[i];
    }
    if (description.LightSampling == ReferenceLightSampling::SeparateDirectional)
    {
        // Keep identity/replay comparisons in normalized SourceId order. The
        // renderer and its GPU packer use this directional-first index order.
        for (uint32 light = 0; light < lights.Count; ++light)
        {
            if (lights.Lights[light].Kind == LightKind::Directional)
            {
                job->LightOrder[job->DirectionalLightCount++] = light;
            }
        }
        uint32 remainingLight = job->DirectionalLightCount;
        for (uint32 light = 0; light < lights.Count; ++light)
        {
            if (lights.Lights[light].Kind != LightKind::Directional)
            {
                job->LightOrder[remainingLight++] = light;
            }
        }
    }
    if (math::TryMakeRandomKey(description.Seed, internal::REFERENCE_RANDOM_DOMAIN, job->Key) !=
        math::MathStatus::Success)
    {
        return Status::InvalidDescription;
    }
    if (job->Scene.Instances.TryEnsureCapacity(instances) == false ||
        job->Scene.Instances.TryResize(instances) == false || job->Pixels.TryEnsureCapacity(pixels) == false ||
        job->Pixels.TryResize(pixels) == false || job->Paths.TryEnsureCapacity(tile) == false ||
        job->Paths.TryResize(tile) == false || job->Rays.TryEnsureCapacity(tile * raysPerPath) == false ||
        job->Rays.TryResize(tile * raysPerPath) == false || job->Hits.TryEnsureCapacity(tile * raysPerPath) == false ||
        job->Hits.TryResize(tile * raysPerPath) == false ||
        job->Scene.Triangles.TryEnsureCapacity(triangles) == false ||
        job->Scene.Triangles.TryResize(triangles) == false || job->Scene.Emitters.TryEnsureCapacity(emitters) == false)
    {
        return Status::OutOfMemory;
    }
    job->Scene.Bounds = math::EmptyAabb3();
    usize triangleAt = 0;
    for (usize i = 0; i < snapshot.Count; ++i)
    {
        const auto& item = snapshot.Items[i];
        if (item.Input.Pass == Layer::Overlay)
        {
            continue;
        }
        const auto& mesh = *MeshRecords[item.MeshSlot].Reference;
        const auto& material = Materials[item.MaterialSlot];
        auto& instance = job->Scene.Instances[job->Scene.InstanceCount];
        instance.Surface = material.Reference.Get();
        instance.SourceId = item.Input.SourceId;
        instance.FirstTriangle = triangleAt;
        instance.TriangleCount = mesh.Indices.GetSize() / 3;
        if (instance.Surface->HasTexture)
        {
            status = rhi::GetTextureCpuContent(Device, material.Texture, description.TextureMip, instance.Texture);
            if (status != Status::Ready)
            {
                return status;
            }
        }
        if (instance.Surface->HasSurfaceMap)
        {
            status =
                rhi::GetTextureCpuContent(Device, material.SurfaceTexture, description.TextureMip, instance.SurfaceMap);
            if (status != Status::Ready)
            {
                return status;
            }
        }
        if (instance.Surface->HasEmissionMap)
        {
            status = rhi::GetTextureCpuContent(Device,
                                               material.EmissionTexture,
                                               description.TextureMip,
                                               instance.EmissionMap);
            if (status != Status::Ready)
            {
                return status;
            }
        }
        math::Matrix3 normalMatrix;
        if (math::TryNormalMatrix(item.Input.Transform, {}, normalMatrix) != math::MathStatus::Success)
        {
            return Status::InvalidDescription;
        }
        for (usize primitive = 0; primitive < instance.TriangleCount; ++primitive)
        {
            auto& triangle = job->Scene.Triangles[triangleAt];
            triangle.Instance = static_cast<uint32>(job->Scene.InstanceCount);
            triangle.Primitive = static_cast<uint32>(primitive);
            for (usize corner = 0; corner < 3; ++corner)
            {
                const auto vertex = mesh.Indices[primitive * 3 + corner];
                triangle.Positions[corner] = math::TransformPoint(item.Input.Transform, mesh.Positions[vertex]);
                triangle.Normals[corner] = internal::ReferenceNormalize(normalMatrix * mesh.Normals[vertex]);
                triangle.Uvs[corner] =
                    instance.Surface->MaterialUvSet == 1 ? mesh.MaterialUvs1[vertex] : mesh.Uvs[vertex];
                const math::Vector4 tangent = mesh.Tangents[vertex];
                const math::Vector3 tangentWorld =
                    math::TransformVector(item.Input.Transform, {tangent.X, tangent.Y, tangent.Z});
                const float32 determinant =
                    math::Dot(item.Input.Transform.Columns[0],
                              math::Cross(item.Input.Transform.Columns[1], item.Input.Transform.Columns[2]));
                triangle.Tangents[corner] = {tangentWorld.X,
                                             tangentWorld.Y,
                                             tangentWorld.Z,
                                             tangent.W * (determinant < 0 ? -1.0F : 1.0F)};
                triangle.Colors[corner] =
                    instance.Surface->AreAuthoredInputsEnabled ? mesh.Colors[vertex] : math::Vector4{1, 1, 1, 1};
                const auto p = triangle.Positions[corner];
                if (math::IsFinite(p) == false || math::Abs(p.X) > internal::MAX_WORLD_COORDINATE ||
                    math::Abs(p.Y) > internal::MAX_WORLD_COORDINATE || math::Abs(p.Z) > internal::MAX_WORLD_COORDINATE)
                {
                    return Status::Unsupported;
                }
                job->Scene.Bounds = math::Merge(job->Scene.Bounds, {p, p});
                // Conservative FP32 affine/barycentric arithmetic allowance, using
                // absolute products before cancellation, not a scene-sized epsilon.
                const math::Vector3 error =
                    internal::ComputeReferencePositionError(item.Input.Transform, mesh.Positions[vertex]);
                triangle.Error = {math::Max(triangle.Error.X, error.X),
                                  math::Max(triangle.Error.Y, error.Y),
                                  math::Max(triangle.Error.Z, error.Z)};
            }
            // Thanks to Dirk Gerrit van Antwerpen, "Solving Self-Intersection
            // Artifacts in DirectX Raytracing", NVIDIA Technical Blog (2023),
            // Error bounds: traversal mixes error across coordinate axes.
            // https://developer.nvidia.com/blog/solving-self-intersection-artifacts-in-directx-raytracing/
            // Adapt the extent term to world-space triangles with this profile's
            // 1e-6 FP32 allowance; this is not the article's RTX-specific bound.
            // A flat triangle at coordinate zero still needs a normal offset.
            float32 extent = 0;
            for (usize corner = 1; corner < 3; ++corner)
            {
                const auto edge = triangle.Positions[corner] - triangle.Positions[0];
                extent =
                    math::Max(extent, math::Max(math::Abs(edge.X), math::Max(math::Abs(edge.Y), math::Abs(edge.Z))));
            }
            const auto traversalError = extent * 2e-6F;
            triangle.Error = triangle.Error + math::Vector3{traversalError, traversalError, traversalError};
            const auto areaVector = math::Cross(triangle.Positions[1] - triangle.Positions[0],
                                                triangle.Positions[2] - triangle.Positions[0]);
            triangle.Area = math::Length(areaVector) * 0.5F;
            const uint32 i0 = mesh.Indices[primitive * 3];
            const uint32 i1 = mesh.Indices[primitive * 3 + 1];
            const uint32 i2 = mesh.Indices[primitive * 3 + 2];
            const auto localNormal =
                math::Cross(mesh.Positions[i1] - mesh.Positions[i0], mesh.Positions[i2] - mesh.Positions[i0]);
            triangle.GeometricNormal = internal::ReferenceNormalize(normalMatrix * localNormal);
            if (math::IsFinite(triangle.Area) == false)
            {
                return Status::Unsupported;
            }
            if (triangle.Area == 0)
            {
                // Preserve original primitive IDs. The oracle/GPU BVH omits zero-area primitives, and
                // native triangle traversal cannot hit them; they must not reject an otherwise valid scene.
                ++job->Info.SkippedTriangles;
                ++triangleAt;
                continue;
            }
            if (math::Length(triangle.GeometricNormal) == 0)
            {
                triangle.GeometricNormal = internal::ReferenceNormalize(areaVector);
            }
            // Shading normals may face away from the winding, or straddle the face: transport orients the
            // geometric normal towards them at each point (OrientReferenceGeometricNormal), as pbrt-v4 does.
            for (auto normal : triangle.Normals)
            {
                if (math::IsFinite(normal) == false || math::Length(normal) == 0)
                {
                    return Status::Unsupported;
                }
            }
            const auto& emission = instance.Surface->Emission;
            if ((emission.X > 0 || emission.Y > 0 || emission.Z > 0) &&
                job->Scene.Emitters.TryAdd(static_cast<uint32>(triangleAt)) == false)
            {
                return Status::OutOfMemory;
            }
            ++triangleAt;
        }
        ++job->Scene.InstanceCount;
    }
    job->Scene.HasDielectric = internal::HasReferenceDielectric(job->Scene);
    status =
        isOracle == true ? internal::BuildReferenceBvh(job->Scene) : internal::BuildReferencePlaneIndex(job->Scene);
    if (status != Status::Ready)
    {
        return status;
    }
    if (hasSubsurface == true)
    {
        status = internal::BuildReferenceSubsurfaceRegions(job->Scene);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    if (job->StrandScene.Spans.IsEmpty() == false)
    {
        job->Scene.Bounds = job->StrandScene.Bounds;
    }
    // Every traversal shares the CPU light proposal, so the CDF does not depend on the oracle BVH.
    status = internal::BuildReferenceEmitterSelection(job->Scene);
    if (status != Status::Ready)
    {
        return status;
    }
    status = internal::PrepareReferenceCamera(*job);
    if (status != Status::Ready)
    {
        return status;
    }
    if (ReferenceFingerprint(*job, remaining - fixed - job->StrandScene.ResidentBytes) == false)
    {
        return Status::OutOfMemory;
    }
    job->Info.Traversal = Reference->Options.Traversal;
    job->Info.LightSampling = description.LightSampling;
    job->Info.MaterialProfile = description.MaterialProfile;
    job->Info.VisibleNormalProposal = description.VisibleNormalProposal;
    job->Info.SamplerVersion = internal::GetReferenceSamplerVersion(description.LightSampling);
    job->Info.Seed = description.Seed;
    job->Info.Width = description.Width;
    job->Info.Height = description.Height;
    job->Info.TargetSamples = description.TargetSamples;
    job->Info.MaxDepth = description.MaxDepth;
    job->Info.SceneFingerprintLow = job->Scene.FingerprintLow;
    job->Info.SceneFingerprintHigh = job->Scene.FingerprintHigh;
    const usize sceneCpuBytes = job->Scene.Instances.GetCapacity() * sizeof(internal::ReferenceInstance) +
                                job->Scene.Triangles.GetCapacity() * sizeof(ReferenceTriangle) +
                                job->Scene.Order.GetCapacity() * sizeof(uint32) +
                                job->Scene.Emitters.GetCapacity() * sizeof(uint32) +
                                job->Scene.EmitterCdf.GetCapacity() * sizeof(uint32) +
                                job->Scene.Nodes.GetCapacity() * sizeof(internal::ReferenceBvhNode);
    job->Info.CpuBytes = sizeof(ReferenceJob) + sceneCpuBytes + job->StrandScene.ResidentBytes +
                         job->Pixels.GetCapacity() * sizeof(internal::ReferenceAccumulator) +
                         job->Paths.GetCapacity() * sizeof(internal::ReferencePath) +
                         job->Rays.GetCapacity() * sizeof(rhi::RayInput) +
                         job->Hits.GetCapacity() * sizeof(rhi::RayResult) +
                         job->ProbeRayStorage.GetCapacity() * sizeof(ReferenceProbeRay);
    if (job->Info.CpuBytes > remaining || transient > remaining - job->Info.CpuBytes)
    {
        return Status::CapacityExceeded;
    }
    job->Stage = ReferenceStage::Primary;
    if (isGpuCompute == true)
    {
        job->Info.GpuBandCount = Reference->Options.GpuBandCount;
        status = PrepareReferenceCompute(*job,
                                         remaining - job->Info.CpuBytes,
                                         Reference->Options.GpuByteBudget - Reference->GpuBytes);
        if (Accepted(status) == false)
        {
            return status;
        }
        // Buffer creation has consumed the packed data. Only the CPU traversal modes
        // use the expanded triangles, BVH and borrowed texture views after setup.
        job->Scene = {};
        job->Info.CpuBytes -= sceneCpuBytes;
    }
    if (isOracle == false && instances != 0)
    {
        Array<rhi::RayInstanceDescription> native;
        Array<Array<float32>> alpha;
        if (native.TryResize(instances) == false || alpha.TryResize(instances) == false)
        {
            return Status::OutOfMemory;
        }
        usize at = 0;
        for (usize i = 0; i < snapshot.Count; ++i)
        {
            const auto& item = snapshot.Items[i];
            if (item.Input.Pass == Layer::Overlay)
            {
                continue;
            }
            const auto& mesh = *MeshRecords[item.MeshSlot].Reference;
            const auto geometry = rhi::GetStatus(Device, mesh.Geometry);
            if (geometry != Status::Ready)
            {
                return geometry == Status::Pending ? Status::NotReady : geometry;
            }
            auto& target = native[at];
            const auto& source = job->Scene.Instances[at];
            const auto& surface = *source.Surface;
            target.Geometry = mesh.Geometry;
            const auto& transform = item.Input.Transform;
            target.Transform[0] = transform.Columns[0].X;
            target.Transform[1] = transform.Columns[1].X;
            target.Transform[2] = transform.Columns[2].X;
            target.Transform[3] = transform.Translation.X;
            target.Transform[4] = transform.Columns[0].Y;
            target.Transform[5] = transform.Columns[1].Y;
            target.Transform[6] = transform.Columns[2].Y;
            target.Transform[7] = transform.Translation.Y;
            target.Transform[8] = transform.Columns[0].Z;
            target.Transform[9] = transform.Columns[1].Z;
            target.Transform[10] = transform.Columns[2].Z;
            target.Transform[11] = transform.Translation.Z;
            target.AlphaMasked = surface.Alpha == MaterialAlpha::Masked;
            target.Opacity = surface.Tint.W;
            target.AlphaCutoff = surface.AlphaCutoff;
            target.UvTransform[0] = surface.UvTransform.X;
            target.UvTransform[1] = surface.UvTransform.Y;
            target.UvTransform[2] = surface.UvTransform.Z;
            target.UvTransform[3] = surface.UvTransform.W;
            target.LinearFilter = surface.Sampler.Filter == rhi::RasterFilter::Linear;
            target.RepeatU = surface.Sampler.U == rhi::RasterAddress::Repeat;
            target.RepeatV = surface.Sampler.V == rhi::RasterAddress::Repeat;
            if (target.AlphaMasked && surface.HasTexture)
            {
                const auto& image = source.Texture;
                const auto size = usize(image.Width) * image.Height;
                if (alpha[at].TryResize(size) == false)
                {
                    return Status::OutOfMemory;
                }
                for (usize y = 0; y < image.Height; ++y)
                {
                    for (usize x = 0; x < image.Width; ++x)
                    {
                        alpha[at][y * image.Width + x] = float32(image.Bytes[y * image.RowPitch + x * 4 + 3]) / 255;
                    }
                }
                target.Alpha = alpha[at].GetData();
                target.Width = image.Width;
                target.Height = image.Height;
            }
            ++at;
        }
        const auto budget = RemainingReferenceRayBytes(status);
        if (status != Status::Ready)
        {
            return status;
        }
        if (budget == 0)
        {
            return Status::CapacityExceeded;
        }
        status = rhi::CreateRayScene(Device, {native.GetData(), instances, budget}, job->Scene.Native);
        if (Accepted(status) == false)
        {
            return status;
        }
        constexpr char SCENE_NAME[] = "Reference/Scene";
        static_cast<void>(rhi::SetDebugName(Device, job->Scene.Native, {SCENE_NAME, sizeof(SCENE_NAME) - 1}));
        job->Stage = status == Status::Pending ? ReferenceStage::Setup : ReferenceStage::Primary;
    }
    const auto result = job->Stage == ReferenceStage::Setup ? Status::Pending : Status::Ready;
    output = core::Move(job);
    return result;
}
Status Renderer::BeginReferenceCapture(Snapshot snapshot,
                                       const ReferenceCaptureDescription& description,
                                       ReferenceCapture& output) noexcept
{
    if (mState.Get() == nullptr || mState->Reference.Get() == nullptr)
    {
        return Status::NotReady;
    }
    const Status admission = RendererAdmission(mState->Device);
    if (admission != Status::Ready)
    {
        return admission;
    }
    if (Access::Owner(output) != 0)
    {
        return Status::InvalidState;
    }
    auto* source = Resolve(mState->SnapshotRecords, mState->Owner, snapshot);
    if (source == nullptr)
    {
        return Status::InvalidHandle;
    }
    auto& state = *mState->Reference;
    usize slot = 0;
    auto status = FreeSlot(state.Captures, slot);
    if (status != Status::Ready)
    {
        return status;
    }
    core::UniquePtr<ReferenceJob> job;
    status = mState->BuildReferenceJob(Access::Slot(snapshot), description, job);
    if (Accepted(status) == false)
    {
        return status;
    }
    auto& record = state.Captures[slot];
    record.SnapshotSlot = Access::Slot(snapshot);
    state.CpuBytes += job->Info.CpuBytes;
    state.GpuBytes += GetReferenceGpuBytes(*job);
    record.Job = core::Move(job);
    record.Used = record.Owned = true;
    ++source->References;
    output = Access::Make<ReferenceCapture>({mState->Owner, record.Generation, slot});
    return status;
}
Status Renderer::Release(ReferenceCapture& handle) noexcept
{
    if (mState.Get() == nullptr || mState->Reference.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    const Status admission = RendererAdmission(mState->Device);
    if (admission != Status::Ready)
    {
        return admission;
    }
    auto* record = Resolve(mState->Reference->Captures, mState->Owner, handle);
    if (record == nullptr)
    {
        return Status::InvalidHandle;
    }
    mState->DropReferenceCapture(Access::Slot(handle));
    handle = {};
    return Status::Ready;
}
Status Renderer::GetStatus(ReferenceCapture handle) const noexcept
{
    if (mState.Get() == nullptr || mState->Reference.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    const Status admission = RendererAdmission(mState->Device, false);
    if (admission != Status::Ready)
    {
        return admission;
    }
    const auto* record = Resolve(mState->Reference->Captures, mState->Owner, handle);
    if (record == nullptr)
    {
        return Status::InvalidHandle;
    }
    if (record->Job->Stage == ReferenceStage::Failed)
    {
        return Status::Failed;
    }
    return record->Job->Stage == ReferenceStage::Complete ? Status::Ready : Status::Pending;
}
Status Renderer::GetReferenceCaptureInfo(ReferenceCapture handle, ReferenceCaptureInfo& output) const noexcept
{
    if (mState.Get() == nullptr || mState->Reference.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    const auto* record = Resolve(mState->Reference->Captures, mState->Owner, handle);
    if (record == nullptr)
    {
        return Status::InvalidHandle;
    }
    output = record->Job->Info;
    return Status::Ready;
}
Status Renderer::TraceReferencePath(ReferenceCapture handle,
                                    const ReferencePathTraceRequest& request,
                                    ReferencePathTraceResult& outResult) const noexcept
{
    if (mState.Get() == nullptr || mState->Reference.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    const Status admission = RendererAdmission(mState->Device);
    if (admission != Status::Ready)
    {
        return admission;
    }
    const internal::ReferenceCaptureRecord* recordOrNull = Resolve(mState->Reference->Captures, mState->Owner, handle);
    if (recordOrNull == nullptr || recordOrNull->Job.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    return internal::TraceReferencePathFromJob(*recordOrNull->Job, request, outResult);
}
Status Renderer::CopyReferencePixels(ReferenceCapture handle, ReferencePixel* output, usize count) const noexcept
{
    if (mState.Get() == nullptr || mState->Reference.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    const auto* record = Resolve(mState->Reference->Captures, mState->Owner, handle);
    if (record == nullptr)
    {
        return Status::InvalidHandle;
    }
    if (count != record->Job->Pixels.GetSize())
    {
        return Status::InvalidDescription;
    }
    return CopyReferencePixelRange(handle, 0, {output, count});
}
Status Renderer::CopyReferencePixelRange(ReferenceCapture capture,
                                         usize firstPixel,
                                         BorrowedView<ReferencePixel> outPixels) const noexcept
{
    if (mState.Get() == nullptr || mState->Reference.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    const internal::ReferenceCaptureRecord* recordOrNull = Resolve(mState->Reference->Captures, mState->Owner, capture);
    if (recordOrNull == nullptr)
    {
        return Status::InvalidHandle;
    }
    const Array<internal::ReferenceAccumulator>& pixels = recordOrNull->Job->Pixels;
    const usize count = outPixels.GetSize();
    if (outPixels.IsValid() == false || count == 0 || firstPixel >= pixels.GetSize() ||
        count > pixels.GetSize() - firstPixel)
    {
        return Status::InvalidDescription;
    }
    for (usize i = 0; i < count; ++i)
    {
        outPixels[i] = internal::ComputeReferencePixel(pixels[firstPixel + i]);
    }
    return Status::Ready;
}
} // namespace ludus::graphics::renderer

namespace ludus::graphics::renderer
{
namespace
{
Status
ReferenceQuery(ReferenceJob& job, rhi::RayQueryProgram program, ReferenceTraversal traversal, usize rayBudget) noexcept
{
    uint64 closest = 0;
    uint64 visibility = 0;
    for (usize i = 0; i < job.QueryCount; ++i)
    {
        const auto origin = internal::ReferenceOrigin(job.Rays[i]);
        if (math::IsFinite(origin) == false || math::Abs(origin.X) > internal::MAX_WORLD_COORDINATE ||
            math::Abs(origin.Y) > internal::MAX_WORLD_COORDINATE ||
            math::Abs(origin.Z) > internal::MAX_WORLD_COORDINATE)
        {
            ++job.Info.InvalidContributions;
            job.Info.Failure = ReferenceFailure::InvalidRayOrigin;
            for (usize path = 0; path < job.PathCount; ++path)
            {
                const auto& candidate = job.Paths[path];
                bool isShadowQuery = false;
                for (uint32 shadow = 0; shadow < candidate.ShadowCount; ++shadow)
                {
                    isShadowQuery = isShadowQuery || candidate.ShadowQueries[shadow] == i;
                }
                if ((job.Stage == ReferenceStage::Primary && path == i) || isShadowQuery == true ||
                    candidate.NextQuery == i)
                {
                    job.Info.FailurePixel = candidate.Pixel;
                    job.Info.FailureDepth = candidate.Depth;
                    job.Info.FailureSample = candidate.Sample;
                    break;
                }
            }
            return Status::Failed;
        }
        if (job.Stage == ReferenceStage::Panes)
        {
            continue; // A segment's walk through panes belongs to its visibility query, which was counted already.
        }
        if (job.Rays[i].VisibilityOnly != 0)
        {
            ++visibility;
        }
        else
        {
            ++closest;
        }
    }
    if (traversal == ReferenceTraversal::CpuOracle || job.Scene.InstanceCount == 0)
    {
        for (usize i = 0; i < job.QueryCount; ++i)
        {
            const auto status = internal::TraceReferenceOracle(job.Scene, job.Rays[i], job.Hits[i]);
            if (status != Status::Ready)
            {
                return status;
            }
        }
        job.Info.ClosestQueries += closest;
        job.Info.VisibilityQueries += visibility;
        return Status::Ready;
    }
    rhi::RayResourceStats stats;
    const auto observed = rhi::GetRayResourceStats(job.Device, stats);
    if (observed != Status::Ready)
    {
        return observed;
    }
    const usize needed = job.QueryCount * (sizeof(rhi::RayInput) + sizeof(rhi::RayResult)) + 16;
    if (stats.ResidentBytes > rayBudget || stats.BuildScratchBytes > rayBudget - stats.ResidentBytes ||
        needed > rayBudget - stats.ResidentBytes - stats.BuildScratchBytes)
    {
        return Status::CapacityExceeded;
    }
    const auto status =
        rhi::SubmitRayQueries(job.Device, program, job.Scene.Native, job.Rays.GetData(), job.QueryCount, job.Batch);
    if (Accepted(status))
    {
        job.Info.ClosestQueries += closest;
        job.Info.VisibilityQueries += visibility;
    }
    return status;
}
Status ReferenceRead(ReferenceJob& job, ReferenceTraversal traversal) noexcept
{
    if (traversal == ReferenceTraversal::CpuOracle || job.Scene.InstanceCount == 0)
    {
        return Status::Ready;
    }
    const auto status = rhi::GetStatus(job.Device, job.Batch);
    if (status != Status::Ready)
    {
        return status;
    }
    const auto read = rhi::ReadRayResults(job.Device, job.Batch, job.Hits.GetData(), job.QueryCount);
    if (read != Status::Ready)
    {
        return read;
    }
    return rhi::Destroy(job.Device, job.Batch);
}
// Apply the closest hits of the shadow segments that cross panes. False records the failing path.
bool AdvanceReferencePanes(ReferenceJob& inoutJob) noexcept
{
    for (usize i = 0; i < inoutJob.PathCount; ++i)
    {
        internal::ReferencePath& path = inoutJob.Paths[i];
        for (uint32 shadow = 0; shadow < path.ShadowCount; ++shadow)
        {
            if (path.CanCrossPanes[shadow] == false)
            {
                continue;
            }
            internal::ReferencePaneWalk& walk = path.PaneWalks[shadow];
            rhi::RayResult hit = inoutJob.Hits[path.ShadowQueries[shadow]];
            if (inoutJob.Info.Traversal == ReferenceTraversal::NativeQueries && hit.Hit == 1)
            {
                internal::ResolveReferenceNativeTie(inoutJob.Scene, walk.Ray, hit);
            }
            const internal::ReferencePaneStep step = internal::AdvanceReferencePaneWalk(inoutJob.Scene, hit, walk);
            if (step == internal::ReferencePaneStep::Failed)
            {
                ++inoutJob.Info.InvalidContributions;
                inoutJob.Info.FailurePixel = path.Pixel;
                inoutJob.Info.FailureDepth = path.Depth;
                inoutJob.Info.FailureSample = path.Sample;
                inoutJob.Info.Failure = ReferenceFailure::InvalidShadowSegment;
                return false;
            }
            if (step != internal::ReferencePaneStep::Continue)
            {
                internal::FinishReferencePaneWalk(step, shadow, inoutJob.Info, path);
                path.CanCrossPanes[shadow] = false;
            }
        }
    }
    return true;
}
// Add every resolved shadow contribution, then prepare the next vertex of each continuing path.
Status ResolveReferenceShadows(ReferenceJob& inoutJob) noexcept
{
    for (usize i = 0; i < inoutJob.PathCount; ++i)
    {
        internal::ReferencePath& path = inoutJob.Paths[i];
        for (uint32 shadow = 0; shadow < path.ShadowCount; ++shadow)
        {
            const float32 transmittance = path.ShadowTransmittances[shadow];
            if (transmittance <= 0)
            {
                continue;
            }
            const math::Vector3 transmitted = path.PendingDirects[shadow] * transmittance;
            if (path.DirectDepth == 0)
            {
                path.Direct = path.Direct + transmitted;
            }
            else
            {
                path.Indirect = path.Indirect + transmitted;
            }
        }
        path.ShadowCount = 0;
        if (path.HasNext == false)
        {
            continue;
        }
        path.Ray = path.Next;
        const Status prepared = internal::PrepareReferenceVertex(inoutJob, inoutJob.Info, path, path.NextHit);
        if (prepared != Status::Ready)
        {
            return prepared;
        }
    }
    return Status::Ready;
}
bool FiniteReferenceSum(const internal::ReferenceSum& sum) noexcept
{
    return math::IsFinite(sum.Value) && math::IsFinite(sum.Compensation) && sum.Value.X >= 0 && sum.Value.Y >= 0 &&
           sum.Value.Z >= 0;
}
} // namespace
Status Renderer::AdvanceReferenceCapture(ReferenceCapture handle) noexcept
{
    return AdvanceReferenceCapture(handle, rhi::SurfaceHandle{});
}
Status Renderer::AdvanceReferenceCapture(ReferenceCapture handle, rhi::SurfaceHandle surface) noexcept
{
    if (mState.Get() == nullptr || mState->Reference.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    const Status admission = RendererAdmission(mState->Device);
    if (admission != Status::Ready)
    {
        return admission;
    }
    auto& state = *mState->Reference;
    auto* record = Resolve(state.Captures, mState->Owner, handle);
    if (record == nullptr)
    {
        return Status::InvalidHandle;
    }
    auto& job = *record->Job;
    if (job.Stage == ReferenceStage::Failed)
    {
        return Status::Failed;
    }
    if (job.Stage == ReferenceStage::Complete)
    {
        return Status::Ready;
    }
    const auto fail = [&job](Status status) noexcept {
        job.Stage = ReferenceStage::Failed;
        return status;
    };
    if (state.Options.Traversal == ReferenceTraversal::GpuCompute)
    {
        const Status pipelines = internal::PollReferenceComputePipelines(mState->Device, state.Compute);
        if (pipelines != Status::Ready)
        {
            return pipelines == Status::Pending ? pipelines : fail(pipelines);
        }
        return internal::AdvanceReferenceCompute(state.Compute, surface, job);
    }
    if (job.Stage == ReferenceStage::Setup)
    {
        const auto status = rhi::GetStatus(job.Device, job.Scene.Native);
        if (status == Status::Pending)
        {
            return status;
        }
        if (status != Status::Ready)
        {
            return fail(status);
        }
        job.Stage = ReferenceStage::Primary;
        return Status::Pending;
    }
    if (job.Stage == ReferenceStage::Primary)
    {
        job.PathCount = math::Min(usize(state.Options.TilePixels), job.Pixels.GetSize() - job.FirstPixel);
        job.QueryCount = job.PathCount;
        for (usize i = 0; i < job.PathCount; ++i)
        {
            auto& path = job.Paths[i];
            path = {};
            path.Pixel = static_cast<uint32>(job.FirstPixel + i);
            path.Sample = job.Pixels[path.Pixel].Samples;
            const auto status = internal::GenerateReferencePrimary(job, path, path.Ray);
            if (status != Status::Ready)
            {
                return fail(status);
            }
            job.Rays[i] = path.Ray;
        }
        if (job.StrandScene.Spans.IsEmpty() == false)
        {
            for (usize i = 0; i < job.PathCount; ++i)
            {
                const Status traced = internal::TraceReferenceStrandPath(job, job.Info, job.Paths[i]);
                if (traced != Status::Ready)
                {
                    return fail(traced);
                }
            }
            job.Stage = ReferenceStage::Commit;
            return Status::Pending;
        }
        const auto status = ReferenceQuery(job, state.Program, state.Options.Traversal, state.Options.RayByteBudget);
        if (Accepted(status) == false)
        {
            return fail(status);
        }
        job.Stage = ReferenceStage::WaitPrimary;
        return Status::Pending;
    }
    if (job.Stage == ReferenceStage::WaitPrimary)
    {
        const auto status = ReferenceRead(job, state.Options.Traversal);
        if (status == Status::Pending)
        {
            return status;
        }
        if (status != Status::Ready)
        {
            return fail(status);
        }
        for (usize i = 0; i < job.PathCount; ++i)
        {
            const Status prepared = internal::PrepareReferenceVertex(job, job.Info, job.Paths[i], job.Hits[i]);
            if (prepared != Status::Ready)
            {
                return fail(prepared);
            }
        }
        job.Stage = ReferenceStage::Bounce;
        return Status::Pending;
    }
    if (job.Stage == ReferenceStage::Bounce)
    {
        job.QueryCount = 0;
        for (usize i = 0; i < job.PathCount; ++i)
        {
            auto& path = job.Paths[i];
            path.NextQuery = ~usize{0};
            for (uint32 shadow = 0; shadow < path.ShadowCount; ++shadow)
            {
                path.ShadowQueries[shadow] = job.QueryCount;
                job.Rays[job.QueryCount++] = path.Shadows[shadow];
            }
            if (path.HasNext)
            {
                path.NextQuery = job.QueryCount;
                job.Rays[job.QueryCount++] = path.Next;
            }
        }
        if (job.QueryCount == 0)
        {
            job.Stage = ReferenceStage::Commit;
            return Status::Pending;
        }
        const auto status = ReferenceQuery(job, state.Program, state.Options.Traversal, state.Options.RayByteBudget);
        if (Accepted(status) == false)
        {
            return fail(status);
        }
        job.Stage = ReferenceStage::WaitBounce;
        return Status::Pending;
    }
    if (job.Stage == ReferenceStage::WaitBounce)
    {
        const auto status = ReferenceRead(job, state.Options.Traversal);
        if (status == Status::Pending)
        {
            return status;
        }
        if (status != Status::Ready)
        {
            return fail(status);
        }
        for (usize i = 0; i < job.PathCount; ++i)
        {
            auto& path = job.Paths[i];
            for (uint32 shadow = 0; shadow < path.ShadowCount; ++shadow)
            {
                const uint32 hit = job.Hits[path.ShadowQueries[shadow]].Hit;
                if (hit > 1)
                {
                    return fail(Status::Failed);
                }
                path.ShadowTransmittances[shadow] = hit == 0 ? 1.0F : 0.0F;
                path.CanCrossPanes[shadow] = hit == 1 && path.CanCrossPanes[shadow] == true;
            }
            path.HasNext = path.NextQuery != ~usize{0};
            if (path.HasNext == true)
            {
                path.NextHit = job.Hits[path.NextQuery];
            }
            path.NextQuery = ~usize{0};
        }
        job.Stage = ReferenceStage::Panes;
    }
    if (job.Stage == ReferenceStage::Panes)
    {
        // Visibility queries promise no hit identity, so every segment that may cross panes walks from its start.
        job.QueryCount = 0;
        for (usize i = 0; i < job.PathCount; ++i)
        {
            internal::ReferencePath& path = job.Paths[i];
            for (uint32 shadow = 0; shadow < path.ShadowCount; ++shadow)
            {
                path.ShadowQueries[shadow] = ~usize{0};
                if (path.CanCrossPanes[shadow] == true)
                {
                    path.ShadowQueries[shadow] = job.QueryCount;
                    job.Rays[job.QueryCount++] = path.PaneWalks[shadow].Ray;
                }
            }
        }
        if (job.QueryCount == 0)
        {
            const Status resolved = ResolveReferenceShadows(job);
            if (resolved != Status::Ready)
            {
                return fail(resolved);
            }
            job.Stage = ReferenceStage::Bounce;
            return Status::Pending;
        }
        const Status status = ReferenceQuery(job, state.Program, state.Options.Traversal, state.Options.RayByteBudget);
        if (Accepted(status) == false)
        {
            return fail(status);
        }
        job.Stage = ReferenceStage::WaitPanes;
        return Status::Pending;
    }
    if (job.Stage == ReferenceStage::WaitPanes)
    {
        const Status status = ReferenceRead(job, state.Options.Traversal);
        if (status == Status::Pending)
        {
            return status;
        }
        if (status != Status::Ready || AdvanceReferencePanes(job) == false)
        {
            return fail(status == Status::Ready ? Status::Failed : status);
        }
        job.Stage = ReferenceStage::Panes;
        return Status::Pending;
    }
    if (job.Stage == ReferenceStage::Commit)
    {
        // Check every candidate sum before publishing any pixel in this tile.
        for (usize i = 0; i < job.PathCount; ++i)
        {
            const auto& path = job.Paths[i];
            auto trial = job.Pixels[path.Pixel];
            trial.Emission.Add(path.Emission);
            trial.Direct.Add(path.Direct);
            trial.Indirect.Add(path.Indirect);
            if (FiniteReferenceSum(trial.Emission) == false || FiniteReferenceSum(trial.Direct) == false ||
                FiniteReferenceSum(trial.Indirect) == false ||
                math::IsFinite(trial.Emission.Value + trial.Direct.Value + trial.Indirect.Value) == false)
            {
                ++job.Info.InvalidContributions;
                job.Info.FailurePixel = path.Pixel;
                job.Info.FailureDepth = path.Depth;
                job.Info.FailureSample = path.Sample;
                job.Info.Failure = ReferenceFailure::InvalidAccumulation;
                return fail(Status::Failed);
            }
            if (trial.Samples >= (uint32{1} << 24) - 1)
            {
                return fail(Status::CapacityExceeded);
            }
        }
        for (usize i = 0; i < job.PathCount; ++i)
        {
            const auto& path = job.Paths[i];
            auto& pixel = job.Pixels[path.Pixel];
            pixel.Emission.Add(path.Emission);
            pixel.Direct.Add(path.Direct);
            pixel.Indirect.Add(path.Indirect);
            ++pixel.Samples;
            ++job.Info.CommittedSamples;
        }
        job.FirstPixel += job.PathCount;
        job.Info.MaximumSamples = job.Info.MinimumSamples + 1;
        if (job.FirstPixel == job.Pixels.GetSize())
        {
            job.FirstPixel = 0;
            ++job.Info.MinimumSamples;
            job.Info.MaximumSamples = job.Info.MinimumSamples;
        }
        job.Info.Complete = job.Info.MinimumSamples >= job.Description.TargetSamples;
        job.Stage = job.Info.Complete ? ReferenceStage::Complete : ReferenceStage::Primary;
        return job.Info.Complete ? Status::Ready : Status::Pending;
    }
    return fail(Status::InvalidState);
}
Status Renderer::UpdateReferenceCapture(ReferenceCapture handle,
                                        Snapshot snapshot,
                                        const ReferenceCaptureDescription& description) noexcept
{
    if (mState.Get() == nullptr || mState->Reference.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    const Status admission = RendererAdmission(mState->Device);
    if (admission != Status::Ready)
    {
        return admission;
    }
    auto* record = Resolve(mState->Reference->Captures, mState->Owner, handle);
    auto* source = Resolve(mState->SnapshotRecords, mState->Owner, snapshot);
    if (record == nullptr || source == nullptr)
    {
        return Status::InvalidHandle;
    }
    LightSelection lights;
    auto status = ValidateReferenceDescription(description, lights);
    if (status != Status::Ready)
    {
        return status;
    }
    internal::ReferenceSky sky;
    status = internal::PrepareReferenceSky(description, sky);
    if (status != Status::Ready)
    {
        return status;
    }
    auto& old = *record->Job;
    if (record->SnapshotSlot == Access::Slot(snapshot) && SameReferenceIntegral(old, description, lights, sky))
    {
        old.Description.TargetSamples = description.TargetSamples;
        old.Info.TargetSamples = description.TargetSamples;
        if (old.Compute.Get() != nullptr)
        {
            return internal::ResumeReferenceCompute(old);
        }
        old.Info.Complete = old.Info.MinimumSamples >= description.TargetSamples;
        if (old.Info.Complete)
        {
            static_cast<void>(rhi::Destroy(old.Device, old.Batch));
            old.Stage = ReferenceStage::Complete;
        }
        else if (old.Stage == ReferenceStage::Complete || old.Stage == ReferenceStage::Failed)
        {
            static_cast<void>(rhi::Destroy(old.Device, old.Batch));
            old.Stage = ReferenceStage::Primary;
        }
        return old.Info.Complete ? Status::Ready : Status::Pending;
    }
    if (old.Info.Revision == LAST_ID)
    {
        return Status::IdentityExhausted;
    }
    core::UniquePtr<ReferenceJob> replacement;
    status = mState->BuildReferenceJob(Access::Slot(snapshot), description, replacement);
    if (Accepted(status) == false)
    {
        return status;
    }
    replacement->Info.Revision = old.Info.Revision + 1;
    ++source->References;
    const auto oldSnapshot = record->SnapshotSlot;
    auto& state = *mState->Reference;
    state.CpuBytes -= old.Info.CpuBytes;
    state.GpuBytes -= GetReferenceGpuBytes(old);
    record->Job.Reset();
    state.CpuBytes += replacement->Info.CpuBytes;
    state.GpuBytes += GetReferenceGpuBytes(*replacement);
    record->Job = core::Move(replacement);
    record->SnapshotSlot = Access::Slot(snapshot);
    --mState->SnapshotRecords[oldSnapshot].References;
    mState->DropSnapshot(oldSnapshot);
    return status;
}
Status
Renderer::EncodeReferenceHdr(ReferenceCapture handle, uint8* output, usize capacity, usize& written) const noexcept
{
    if (mState.Get() == nullptr || mState->Reference.Get() == nullptr)
    {
        return Status::InvalidHandle;
    }
    const auto* record = Resolve(mState->Reference->Captures, mState->Owner, handle);
    if (record == nullptr)
    {
        return Status::InvalidHandle;
    }
    const auto& job = *record->Job;
    if (job.Description.ProbeRays.IsEmpty() == false)
    {
        return Status::Unsupported;
    }
    constexpr usize headerBytes = 256;
    constexpr usize pixelBytes = 16;
    if (job.Pixels.GetSize() > (~usize{0} - headerBytes) / pixelBytes)
    {
        return Status::CapacityExceeded;
    }
    const auto size = headerBytes + job.Pixels.GetSize() * pixelBytes;
    if (output == nullptr)
    {
        return Status::InvalidDescription;
    }
    if (capacity < size)
    {
        return Status::CapacityExceeded;
    }
    std::memset(output, 0, headerBytes);
    const uint8 magic[8]{'L', 'U', 'H', 'D', 'R', '0', '1', 0};
    std::memcpy(output, magic, sizeof(magic));
    Put32(output + 8, 1);
    Put32(output + 12, job.Info.ProfileVersion);
    Put32(output + 16, job.Info.SamplerVersion);
    Put32(output + 20, static_cast<uint32>(headerBytes));
    Put32(output + 24, job.Description.Width);
    Put32(output + 28, job.Description.Height);
    Put32(output + 32, job.Description.TargetSamples);
    Put32(output + 36, job.Description.MaxDepth);
    Put32(output + 40, job.Description.RouletteDepth);
    const uint32 flags = internal::ComputeReferenceHdrFlags(job.Description,
                                                            job.Info.Traversal,
                                                            job.Info.Complete,
                                                            internal::HasReferenceMedium(job.Medium));
    LUDUS_ASSERT(internal::AreReferenceHdrFlagsValid(flags) == true);
    Put32(output + 44, flags);
    Put64(output + 48, job.Description.Seed);
    Put64(output + 56, job.Info.Revision);
    Put64(output + HDR_SCENE_FINGERPRINT_OFFSET, job.Info.SceneFingerprintLow);
    Put64(output + HDR_SCENE_FINGERPRINT_OFFSET + sizeof(uint64), job.Info.SceneFingerprintHigh);
    PutFloat(output + HDR_OPTICAL_WAVELENGTH_OFFSET, job.Description.OpticalWavelengthWorld);
    PutFloat(output + 80, job.Description.SecondaryDistance);
    Put32(output + 84, job.Description.TextureMip);
    Put32(output + 88, static_cast<uint32>(job.Description.LightCount));
    usize at = 96;
    for (const auto& column : job.Description.WorldToClip.Columns)
    {
        PutFloat(output + at, column.X);
        PutFloat(output + at + 4, column.Y);
        PutFloat(output + at + 8, column.Z);
        PutFloat(output + at + 12, column.W);
        at += 16;
    }
    PutFloat(output + 160, job.Description.CameraPosition.X);
    PutFloat(output + 164, job.Description.CameraPosition.Y);
    PutFloat(output + 168, job.Description.CameraPosition.Z);
    PutFloat(output + 172, job.Description.Environment.X);
    PutFloat(output + 176, job.Description.Environment.Y);
    PutFloat(output + 180, job.Description.Environment.Z);
    if (internal::HasReferenceMedium(job.Medium) == true)
    {
        PutFloat(output + HDR_MEDIUM_ABSORPTION_OFFSET, job.Medium.AbsorptionPerWorld.X);
        PutFloat(output + HDR_MEDIUM_ABSORPTION_OFFSET + sizeof(float32), job.Medium.AbsorptionPerWorld.Y);
        PutFloat(output + HDR_MEDIUM_ABSORPTION_OFFSET + 2 * sizeof(float32), job.Medium.AbsorptionPerWorld.Z);
        Put32(output + HDR_MEDIUM_TRIANGLES_OFFSET,
              static_cast<uint32>(job.Medium.CornersWorld.GetSize() / REFERENCE_MEDIUM_TRIANGLE_CORNERS));
        PutFloat(output + HDR_MEDIUM_SCATTERING_OFFSET, job.Medium.ScatteringPerWorld.X);
        PutFloat(output + HDR_MEDIUM_SCATTERING_OFFSET + sizeof(float32), job.Medium.ScatteringPerWorld.Y);
        PutFloat(output + HDR_MEDIUM_SCATTERING_OFFSET + 2 * sizeof(float32), job.Medium.ScatteringPerWorld.Z);
        Put32(output + HDR_MEDIUM_PHASE_OFFSET, static_cast<uint32>(job.Medium.Phase));
    }
    if (job.Description.Lens.ApertureDiameterWorld > 0)
    {
        const ReferenceThinLens& lens = job.Description.Lens;
        PutFloat(output + HDR_LENS_APERTURE_OFFSET, lens.ApertureDiameterWorld);
        PutFloat(output + HDR_LENS_FOCUS_OFFSET, lens.IsFocusedAtInfinity == true ? 0 : lens.FocusDistanceWorld);
        Put32(output + HDR_LENS_BLADE_COUNT_OFFSET, lens.BladeCount);
        PutFloat(output + HDR_LENS_BLADE_ROTATION_OFFSET, lens.BladeCount == 0 ? 0 : lens.BladeRotationRadians);
    }
    for (usize i = 0; i < job.Pixels.GetSize(); ++i)
    {
        // The file holds the bits that CopyReferencePixels returns.
        const ReferencePixel pixel = internal::ComputeReferencePixel(job.Pixels[i]);
        auto* target = output + headerBytes + i * pixelBytes;
        PutFloat(target, pixel.Radiance.X);
        PutFloat(target + sizeof(float32), pixel.Radiance.Y);
        PutFloat(target + 2 * sizeof(float32), pixel.Radiance.Z);
        Put32(target + 12, pixel.Samples);
    }
    written = size;
    return Status::Ready;
}
} // namespace ludus::graphics::renderer
