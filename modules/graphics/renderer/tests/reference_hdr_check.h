#pragma once

// Checks an encoded LUHDR01 capture against its request and the committed pixels, and saves it for
// scripts/python/check_reference_hdr.py when LUDUS_REFERENCE_HDR_DIRECTORY names a directory.
#include "../src/internal/reference_hdr_format.h"

#include <test_files.hpp>

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/hash/hash.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/renderer.hpp>

#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <cstdlib>
#include <cstring>
#include <string>

namespace ludus::graphics::renderer::test
{
using namespace ludus::foundation;

inline constexpr usize HDR_HEADER_BYTES = 256;
inline constexpr usize HDR_PIXEL_BYTES = 3 * sizeof(float32) + sizeof(uint32);
inline constexpr usize HDR_FLAGS_OFFSET = 44;
inline constexpr usize HDR_MATRIX_VALUES = 16;

// The names the offline tools report, taken from the request rather than from the flags word under test.
[[nodiscard]] inline const char* GetSettingName(ReferenceTraversal value) noexcept
{
    switch (value)
    {
        case ReferenceTraversal::NativeQueries:
            return "native_queries";
        case ReferenceTraversal::CpuOracle:
            return "cpu_oracle";
        case ReferenceTraversal::GpuCompute:
            return "gpu_compute";
    }
    return "unknown";
}

[[nodiscard]] inline const char* GetSettingName(ReferenceOpticalConnection value) noexcept
{
    switch (value)
    {
        case ReferenceOpticalConnection::AngularSpectrum:
            return "angular_spectrum";
        case ReferenceOpticalConnection::UtdEdgeDiffraction:
            return "utd_edge_diffraction";
        case ReferenceOpticalConnection::FraunhoferEdgeDiffraction:
            return "fraunhofer_edge_diffraction";
        case ReferenceOpticalConnection::UtdMultipleEdgeDiffraction:
            return "utd_multiple_edge_diffraction";
    }
    return "unknown";
}

[[nodiscard]] inline const char* GetSettingName(ReferenceOpticalSpectrum value) noexcept
{
    return value == ReferenceOpticalSpectrum::Visible ? "visible" : "monochromatic";
}

[[nodiscard]] inline const char* GetSettingName(ReferenceOpticalPathSampling value) noexcept
{
    switch (value)
    {
        case ReferenceOpticalPathSampling::CameraSubpaths:
            return "camera_subpaths";
        case ReferenceOpticalPathSampling::Bidirectional:
            return "bidirectional";
        case ReferenceOpticalPathSampling::BidirectionalLightSubpaths:
            return "bidirectional_light_subpaths";
    }
    return "unknown";
}

[[nodiscard]] inline const char* GetSettingName(ReferenceOpticalLightSampling value) noexcept
{
    return value == ReferenceOpticalLightSampling::WaveTerms ? "wave_terms" : "classical";
}

[[nodiscard]] inline const char* GetSettingName(ReferenceOpticalPolarization value) noexcept
{
    return value == ReferenceOpticalPolarization::Polarimetric ? "polarimetric" : "scalar";
}

[[nodiscard]] inline const char* GetSettingName(ReferenceOpticalEdgeBoundary value) noexcept
{
    return value == ReferenceOpticalEdgeBoundary::Conducting ? "conducting" : "absorbing";
}

[[nodiscard]] inline const char* GetSettingName(ReferenceLightSampling value) noexcept
{
    switch (value)
    {
        case ReferenceLightSampling::UniformArea:
            return "uniform_area";
        case ReferenceLightSampling::ResampledProjectedSolidAngle:
            return "resampled_projected_solid_angle";
        case ReferenceLightSampling::ResampledFormFactor:
            return "resampled_form_factor";
        case ReferenceLightSampling::SeparateDirectional:
            return "separate_directional";
    }
    return "unknown";
}

[[nodiscard]] inline const char* GetSettingName(ReferenceMaterialProfile value) noexcept
{
    return value == ReferenceMaterialProfile::MultipleScatteringGgx ? "multiple_scattering_ggx" : "single_scattering";
}

/// Characters of a test name that a capture file keeps; every other one becomes an underscore.
[[nodiscard]] inline std::string MakeFileStem(const std::string& text)
{
    std::string stem = text;
    for (char& character : stem)
    {
        const bool isKept = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                            (character >= '0' && character <= '9') || character == '-';
        character = isKept == true ? character : '_';
    }
    return stem;
}

/// JSON array of the bit patterns of `values`, which the check compares exactly.
[[nodiscard]] inline std::string MakeBitsText(BorrowedView<const float32> values)
{
    std::string text = "[";
    for (usize i = 0; i < values.GetSize(); ++i)
    {
        text += (i == 0 ? "" : ", ") + std::to_string(std::bit_cast<uint32>(values[i]));
    }
    return text + "]";
}

/// MakeBitsText of the vector's components.
[[nodiscard]] inline std::string MakeBitsText(math::Vector3 value)
{
    const StaticArray<float32, 3> components{value.X, value.Y, value.Z};
    return MakeBitsText({components.GetData(), components.GetSize()});
}

/// JSON members of the requested settings that capture_hdr.py must report. Every float32 keeps its bit pattern.
[[nodiscard]] inline std::string MakeRequestText(const ReferenceCaptureDescription& description)
{
    const bool isOptical = description.OpticalWavelengthWorld > 0;
    const auto quote = [](const char* text) { return std::string("\"") + text + "\""; };
    const auto optical = [&](const char* text) { return isOptical == true ? quote(text) : std::string("null"); };
    const auto boolean = [](bool isSet) { return std::string(isSet == true ? "true" : "false"); };
    StaticArray<float32, HDR_MATRIX_VALUES> worldToClip{};
    usize matrixValue = 0;
    for (const math::Vector4& column : description.WorldToClip.Columns)
    {
        for (const float32 value : {column.X, column.Y, column.Z, column.W})
        {
            worldToClip[matrixValue++] = value;
        }
    }
    std::string medium;
    std::string mediumBits;
    if (description.MediumOrNull != nullptr)
    {
        const ReferenceMediumDescription& requested = *description.MediumOrNull;
        const usize triangles = requested.BoundaryCornersWorld.GetSize() / REFERENCE_MEDIUM_TRIANGLE_CORNERS;
        medium = ", \"medium_phase\": " +
                 quote(requested.Phase == ReferenceMediumPhase::Rayleigh ? "rayleigh" : "isotropic") +
                 ", \"medium_boundary_triangles\": " + std::to_string(triangles);
        mediumBits = ", \"medium_absorption_per_world\": " + MakeBitsText(requested.AbsorptionPerWorld) +
                     ", \"medium_scattering_per_world\": " + MakeBitsText(requested.ScatteringPerWorld);
    }
    std::string lens;
    std::string lensBits;
    const bool hasLens = description.Lens.ApertureDiameterWorld > 0;
    if (hasLens == true)
    {
        // The reader reports an infinite focus as zero here, and no rotation for a circular aperture.
        const float32 focusWorld =
            description.Lens.IsFocusedAtInfinity == true ? 0.0F : description.Lens.FocusDistanceWorld;
        const float32 rotationRadians = description.Lens.BladeCount == 0 ? 0.0F : description.Lens.BladeRotationRadians;
        lens = ", \"lens_blade_count\": " + std::to_string(description.Lens.BladeCount);
        lensBits = ", \"lens_aperture_diameter_world\": " + MakeBitsText({&description.Lens.ApertureDiameterWorld, 1}) +
                   ", \"lens_focus_distance_world\": " + MakeBitsText({&focusWorld, 1}) +
                   ", \"lens_blade_rotation_radians\": " + MakeBitsText({&rotationRadians, 1});
    }
    return "\"center_rays\": " + boolean(description.CenterRays) +
           ", \"orthographic\": " + boolean(description.OrthographicCamera) +
           ", \"reverse_depth\": " + boolean(description.ReverseZ) +
           ", \"infinite_far\": " + boolean(description.InfiniteFar) +
           ", \"has_medium\": " + boolean(description.MediumOrNull != nullptr) + ", \"has_lens\": " + boolean(hasLens) +
           ", \"optical_connection\": " + optical(GetSettingName(description.OpticalConnection)) +
           ", \"optical_spectrum\": " + optical(GetSettingName(description.OpticalSpectrum)) +
           ", \"optical_path_sampling\": " + optical(GetSettingName(description.OpticalPathSampling)) +
           ", \"optical_light_sampling\": " + optical(GetSettingName(description.OpticalLightSampling)) +
           ", \"optical_polarization\": " + optical(GetSettingName(description.OpticalPolarization)) +
           ", \"optical_edge_boundary\": " + optical(GetSettingName(description.OpticalEdgeBoundary)) +
           ", \"light_sampling\": " + quote(GetSettingName(description.LightSampling)) +
           ", \"material_profile\": " + quote(GetSettingName(description.MaterialProfile)) +
           ", \"width\": " + std::to_string(description.Width) + ", \"height\": " + std::to_string(description.Height) +
           ", \"target_samples\": " + std::to_string(description.TargetSamples) +
           ", \"max_depth\": " + std::to_string(description.MaxDepth) +
           ", \"roulette_depth\": " + std::to_string(description.RouletteDepth) +
           ", \"seed\": " + std::to_string(description.Seed) +
           ", \"texture_mip\": " + std::to_string(description.TextureMip) +
           ", \"light_count\": " + std::to_string(description.LightCount) + medium + lens + ", \"float32_bits\": {" +
           "\"optical_wavelength_world\": " + MakeBitsText({&description.OpticalWavelengthWorld, 1}) +
           ", \"secondary_distance\": " + MakeBitsText({&description.SecondaryDistance, 1}) +
           ", \"camera_position\": " + MakeBitsText(description.CameraPosition) +
           ", \"environment\": " + MakeBitsText(description.Environment) +
           ", \"world_to_clip\": " + MakeBitsText({worldToClip.GetData(), worldToClip.GetSize()}) + mediumBits +
           lensBits + "}";
}

/// JSON object of the settings that capture_hdr.py must report for this capture.
[[nodiscard]] inline std::string MakeSettingsText(const ReferenceCaptureDescription& description,
                                                  const ReferenceCaptureInfo& info)
{
    return std::string("{\"traversal\": \"") + GetSettingName(info.Traversal) +
           "\", \"partial\": " + (info.Complete == true ? "false, " : "true, ") + MakeRequestText(description) + "}\n";
}

/// File name of a request, shared by its two traversals: the test, the scene digest and a digest of every requested
/// setting. The last one covers the polarization settings, which neither the file nor the scene digest records.
[[nodiscard]] inline std::string MakeRequestName(const std::string& testName,
                                                 const ReferenceCaptureDescription& description,
                                                 const ReferenceCaptureInfo& info)
{
    const StaticArray<float32, 5> scalars{description.OpticalAnalyzerEllipticity,
                                          description.OpticalLightPolarizerEllipticity,
                                          description.OpticalPlateOrdinaryIndex,
                                          description.OpticalPlateExtraordinaryIndex,
                                          description.OpticalPlateThicknessWorld};
    std::string request = MakeRequestText(description);
    for (const bool isSet :
         {description.HasOpticalAnalyzer, description.HasOpticalLightPolarizer, description.HasOpticalPlate})
    {
        request += isSet == true ? '1' : '0';
    }
    for (const math::Vector3 axis : {description.OpticalAnalyzerAxisWorld,
                                     description.OpticalLightPolarizerAxisWorld,
                                     description.OpticalPlateNormalWorld,
                                     description.OpticalPlateAxisWorld})
    {
        request += MakeBitsText(axis);
    }
    request += MakeBitsText({scalars.GetData(), scalars.GetSize()});
    const Fingerprint128 digest =
        StableFingerprint128({reinterpret_cast<const uint8*>(request.data()), request.size()});
    return MakeFileStem(testName) + "." + std::to_string(info.SceneFingerprintLow) + "-" + std::to_string(digest.Low);
}

/// Encode a capture and require its flags and pixel records to match the request and CopyReferencePixels.
/// With LUDUS_REFERENCE_HDR_DIRECTORY set, also write `name`.luhdr, .pixels (the copied means and counts in the
/// file's record layout) and .json (MakeSettingsText).
/// A file cannot hold sensor rays: a capture with ProbeRays must be refused and writes nothing.
inline void CheckReferenceHdr(const Renderer& renderer,
                              ReferenceCapture capture,
                              const ReferenceCaptureDescription& description,
                              const std::string& name)
{
    CAPTURE(name);
    ReferenceCaptureInfo info;
    REQUIRE(renderer.GetReferenceCaptureInfo(capture, info) == rhi::RasterStatus::Ready);
    const usize pixelCount = usize{description.Width} * description.Height;
    Array<ReferencePixel> pixels;
    Array<uint8> records;
    Array<uint8> bytes;
    REQUIRE(pixels.TryResize(pixelCount) == true);
    REQUIRE(records.TryResize(pixelCount * HDR_PIXEL_BYTES) == true);
    REQUIRE(bytes.TryResize(HDR_HEADER_BYTES + records.GetSize()) == true);
    REQUIRE(renderer.CopyReferencePixels(capture, pixels.GetData(), pixelCount) == rhi::RasterStatus::Ready);
    for (usize i = 0; i < pixelCount; ++i)
    {
        uint8* record = records.GetData() + i * HDR_PIXEL_BYTES;
        std::memcpy(record, &pixels[i].Radiance.X, sizeof(float32));
        std::memcpy(record + sizeof(float32), &pixels[i].Radiance.Y, sizeof(float32));
        std::memcpy(record + 2 * sizeof(float32), &pixels[i].Radiance.Z, sizeof(float32));
        std::memcpy(record + 3 * sizeof(float32), &pixels[i].Samples, sizeof(uint32));
    }
    usize written = 0;
    const rhi::RasterStatus encoded = renderer.EncodeReferenceHdr(capture, bytes.GetData(), bytes.GetSize(), written);
    if (description.ProbeRays.IsEmpty() == false)
    {
        REQUIRE(encoded == rhi::RasterStatus::Unsupported);
        return;
    }
    REQUIRE(encoded == rhi::RasterStatus::Ready);
    REQUIRE(written == bytes.GetSize());
    uint32 flags = 0;
    REQUIRE(TryReadLittleEndian({bytes.GetData() + HDR_FLAGS_OFFSET, sizeof(uint32)}, flags) == true);
    CHECK(flags == internal::ComputeReferenceHdrFlags(description,
                                                      info.Traversal,
                                                      info.Complete,
                                                      description.MediumOrNull != nullptr));
    CHECK(internal::AreReferenceHdrFlagsValid(flags) == true);
    CHECK(std::memcmp(bytes.GetData() + HDR_HEADER_BYTES, records.GetData(), records.GetSize()) == 0);
    const char* directoryOrNull = std::getenv("LUDUS_REFERENCE_HDR_DIRECTORY");
    if (directoryOrNull == nullptr)
    {
        return;
    }
    const std::string path = std::string(directoryOrNull) + "/" + name;
    const std::string settings = MakeSettingsText(description, info);
    REQUIRE(ludus::test_support::WriteFile(path + ".luhdr", {bytes.GetData(), bytes.GetSize()}) == true);
    REQUIRE(ludus::test_support::WriteFile(path + ".pixels", {records.GetData(), records.GetSize()}) == true);
    REQUIRE(ludus::test_support::WriteFile(path + ".json",
                                           {reinterpret_cast<const uint8*>(settings.data()), settings.size()}) == true);
}

/// CheckReferenceHdr for a finished capture as an unfinished one: raise its target by a sample, which keeps every
/// committed sample and leaves the capture incomplete. `name` must differ from the complete file's.
inline void CheckExtendedReferenceHdr(Renderer& inoutRenderer,
                                      Snapshot snapshot,
                                      ReferenceCapture capture,
                                      const ReferenceCaptureDescription& description,
                                      const std::string& name)
{
    ReferenceCaptureDescription extended = description;
    ++extended.TargetSamples;
    REQUIRE(inoutRenderer.UpdateReferenceCapture(capture, snapshot, extended) == rhi::RasterStatus::Pending);
    ReferenceCaptureInfo info;
    REQUIRE(inoutRenderer.GetReferenceCaptureInfo(capture, info) == rhi::RasterStatus::Ready);
    REQUIRE(info.Complete == false);
    REQUIRE(info.MinimumSamples == description.TargetSamples);
    CheckReferenceHdr(inoutRenderer, capture, extended, name);
}
} // namespace ludus::graphics::renderer::test
