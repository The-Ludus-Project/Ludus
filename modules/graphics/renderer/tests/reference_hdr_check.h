#pragma once

// Checks an encoded LUHDR01 capture against its request and the committed pixels, and saves it for
// scripts/python/check_reference_hdr.py when LUDUS_REFERENCE_HDR_DIRECTORY names a directory.
#include "../src/internal/reference_hdr_format.h"

#include <test_files.hpp>

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/renderer.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <cstring>
#include <string>

namespace ludus::graphics::renderer::test
{
using namespace ludus::foundation;

inline constexpr usize HDR_HEADER_BYTES = 256;
inline constexpr usize HDR_PIXEL_BYTES = 3 * sizeof(float32) + sizeof(uint32);
inline constexpr usize HDR_FLAGS_OFFSET = 44;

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

/// JSON object of the settings that capture_hdr.py must report for this capture.
[[nodiscard]] inline std::string MakeSettingsText(const ReferenceCaptureDescription& description,
                                                  const ReferenceCaptureInfo& info)
{
    const bool isOptical = description.OpticalWavelengthWorld > 0;
    const auto quote = [](const char* text) { return std::string("\"") + text + "\""; };
    const auto optical = [&](const char* text) { return isOptical == true ? quote(text) : std::string("null"); };
    const auto boolean = [](bool isSet) { return std::string(isSet == true ? "true" : "false"); };
    return "{\"traversal\": " + quote(GetSettingName(info.Traversal)) +
           ", \"partial\": " + boolean(info.Complete == false) +
           ", \"center_rays\": " + boolean(description.CenterRays) +
           ", \"orthographic\": " + boolean(description.OrthographicCamera) +
           ", \"reverse_depth\": " + boolean(description.ReverseZ) +
           ", \"infinite_far\": " + boolean(description.InfiniteFar) +
           ", \"has_medium\": " + boolean(description.MediumOrNull != nullptr) +
           ", \"optical_connection\": " + optical(GetSettingName(description.OpticalConnection)) +
           ", \"optical_spectrum\": " + optical(GetSettingName(description.OpticalSpectrum)) +
           ", \"optical_path_sampling\": " + optical(GetSettingName(description.OpticalPathSampling)) +
           ", \"optical_light_sampling\": " + optical(GetSettingName(description.OpticalLightSampling)) +
           ", \"optical_polarization\": " + optical(GetSettingName(description.OpticalPolarization)) +
           ", \"optical_edge_boundary\": " + optical(GetSettingName(description.OpticalEdgeBoundary)) + "}\n";
}

/// Encode a capture and require its flags and pixel records to match the request and CopyReferencePixels.
/// With LUDUS_REFERENCE_HDR_DIRECTORY set, also write `name`.luhdr, .pixels (the copied means and counts in the
/// file's record layout) and .json (MakeSettingsText).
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
    REQUIRE(renderer.EncodeReferenceHdr(capture, bytes.GetData(), bytes.GetSize(), written) ==
            rhi::RasterStatus::Ready);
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
} // namespace ludus::graphics::renderer::test
