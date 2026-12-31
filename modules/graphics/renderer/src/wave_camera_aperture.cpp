#include <ludus/graphics/renderer/wave_camera_aperture.hpp>

#include "wave_camera_aperture_convolve_slots.h"
#include "wave_camera_aperture_ensemble_slots.h"
#include "wave_camera_aperture_psf_slots.h"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/complex.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/compute_workload.hpp>
#include <ludus/graphics/rhi/lifetime.h>

#include <cstring>
#include <new>

// Thanks to Yuxiang Sun, Gladimir V. G. Baranoski, Frank Fan and Scott Steinfield,
// "A Phasor-based Camera-Space Construction for Making Radiometric Accumulation Assumptions Explicit",
// EGSR 2026, https://doi.org/10.2312/sr.20261012, sections 3.4, 4.3, Eqs. 8-9, and Fig. 10.
// Design #3802 and implementation #3803: docs/architecture/rendering-algorithms.md.
//
// Thanks to W. B. Gordon, "Far-Field Approximations to the Kirchhoff-Helmholtz Representations
// of Scattered Fields", IEEE Trans. Antennas Propag. 23(4), 1975, and K. T. McDonald, for the
// divergence-theorem closed-form polygon Fourier transform used as an independent oracle against
// pupil-grid midpoint quadrature.
namespace ludus::graphics::renderer
{
namespace
{
namespace convolve_slots = ludus::shaders::wave_camera_aperture_convolve::slots;
namespace ensemble_slots = ludus::shaders::wave_camera_aperture_ensemble::slots;
namespace math = foundation::math;
namespace psf_slots = ludus::shaders::wave_camera_aperture_psf::slots;
namespace threading = foundation::threading;
namespace time = foundation::time;

using foundation::Array;
using foundation::BorrowedView;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::StaticArray;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;
using Status = rhi::RasterStatus;

/// Quadrature samples for Bessel J_0 / J_1 integral representation on [0, pi].
constexpr uint32 BESSEL_QUADRATURE_SAMPLES = 256;
/// Small-argument threshold for sinc(t) = sin(t) / t Taylor series.
constexpr float64 SINC_TAYLOR_THRESHOLD = 1.0e-4;
/// Small-wavenumber threshold (in m^-1) below which the polygon FT equals its exact area.
constexpr float64 POLYGON_ZERO_K_SQUARED = 1.0e-20;
/// Maximum allowed phase advance across one pupil quadrature cell at the kernel corner (radians).
constexpr float64 MAX_PUPIL_PHASE_STEP_RADIANS = math::kHalfPi;
/// Tolerance above unit energy allowed for a single normalized PSF intensity tap.
constexpr float64 MAX_UNIT_TAP_TOLERANCE = 1.0e-3;
/// Wait bound for synchronous GPU execution and readback inside CameraApertureGpuSession.
constexpr uint64 GPU_COMPLETION_TIMEOUT_NANOSECONDS = uint64{60} * time::NANOSECONDS_PER_SECOND;
/// Poll sleep interval while awaiting GPU completion.
constexpr time::Duration GPU_POLL_INTERVAL = time::Microseconds(250);
/// FNV-1a 64-bit offset basis.
constexpr uint64 FNV1A_OFFSET_BASIS = 14695981039346656037ULL;
/// FNV-1a 64-bit prime.
constexpr uint64 FNV1A_PRIME = 1099511628211ULL;
/// Maximum bytes of an individual GPU readback slice fallback when device reports zero transfer bytes.
constexpr usize FALLBACK_TRANSFER_BYTES = usize{64} * 1024;
/// Number of 32-bit words in one Vector4 / uint32x4 parameter record.
constexpr usize VECTOR_WORD_COUNT = 4;
/// Number of 32-bit words in one ensemble parameter buffer.
constexpr usize ENSEMBLE_PARAMETER_WORD_COUNT = 8;
/// Number of Vector4 image buffers allocated on the GPU per active run (input, primary output, secondary output).
constexpr usize RUN_IMAGE_BUFFER_COUNT = 3;
/// Number of buffers bound to the PSF workload (parameters, psfOut).
constexpr usize PSF_BUFFER_COUNT = 2;
/// Number of buffers bound to the convolution and ensemble workloads.
constexpr usize RUN_BUFFER_COUNT = 5;
/// Buffer slot index of the primary output buffer (filtered colors or ensemble mean).
constexpr usize PRIMARY_OUTPUT_BUFFER_INDEX = 3;
/// Buffer slot index of the secondary output buffer (edge loss or ensemble variance).
constexpr usize SECONDARY_OUTPUT_BUFFER_INDEX = 4;
/// Bit shift separating the high 32 bits of a 64-bit Philox key.
constexpr uint32 KEY_HIGH_SHIFT = 32;
/// Mask extracting the low 32 bits of a 64-bit Philox key.
constexpr uint64 KEY_LOW_MASK = 0xffffffffULL;
/// RGB channel count used by linear radiance sums.
constexpr usize RGB_CHANNEL_COUNT = 3;
/// Rec. 709 luminance weights matching the renderer's photometric proxy.
constexpr float64 LUMINANCE_WEIGHT_R = 0.2126;
constexpr float64 LUMINANCE_WEIGHT_G = 0.7152;
constexpr float64 LUMINANCE_WEIGHT_B = 0.0722;

void SetValidation(CameraApertureValidation& outValidation, CameraApertureProblem problem, const char* message) noexcept
{
    outValidation.Problem = problem;
    outValidation.Message.Clear();
    if (message != nullptr)
    {
        static_cast<void>(outValidation.Message.TryAssign(message));
    }
}

void ClearValidation(CameraApertureValidation& outValidation) noexcept
{
    outValidation.Problem = CameraApertureProblem::None;
    outValidation.Message.Clear();
}

[[nodiscard]] bool IsPositiveFinite(float64 value) noexcept
{
    return math::IsFinite(value) == true && value > 0.0;
}

[[nodiscard]] float64 EvaluateSinc(float64 argument) noexcept
{
    if (math::Abs(argument) < SINC_TAYLOR_THRESHOLD)
    {
        const float64 squared = argument * argument;
        constexpr float64 INV_SIX = 1.0 / 6.0;
        constexpr float64 INV_ONE_TWENTY = 1.0 / 120.0;
        return 1.0 - squared * INV_SIX + squared * squared * INV_ONE_TWENTY;
    }
    return math::Sin(argument) / argument;
}

/// Evaluate Bessel J_0(u) and J_1(u) via the periodic integral representation on [0, pi].
/// Spectral accuracy (better than 1e-14) for |u| <= 60 without polynomial coefficient tables.
void EvaluateBesselJ0J1(float64 argument, float64& outJ0, float64& outJ1) noexcept
{
    const float64 step = math::kPi / static_cast<float64>(BESSEL_QUADRATURE_SAMPLES);
    float64 sumJ0 = 0.0;
    float64 sumJ1 = 0.0;
    for (uint32 index = 0; index < BESSEL_QUADRATURE_SAMPLES; ++index)
    {
        const float64 theta = (static_cast<float64>(index) + 0.5) * step;
        const float64 sineTheta = math::Sin(theta);
        sumJ0 += math::Cos(argument * sineTheta);
        sumJ1 += math::Cos(theta - argument * sineTheta);
    }
    outJ0 = sumJ0 / static_cast<float64>(BESSEL_QUADRATURE_SAMPLES);
    outJ1 = sumJ1 / static_cast<float64>(BESSEL_QUADRATURE_SAMPLES);
}

struct CpuPupilQuery final
{
    float64 SensorXMetres = 0.0;
    float64 SensorYMetres = 0.0;
    float64 RadiusMetres = 0.0;
    float64 BladeRotationRadians = 0.0;
    float64 InvWavelengthFocal = 0.0;
    float64 PupilStepMetres = 0.0;
    uint32 PupilResolution = 0;
    uint32 BladeCount = 0;
};

struct ExecutionTimings final
{
    uint64 ExecuteNanoseconds = 0;
    uint64 ReadbackNanoseconds = 0;
};

[[nodiscard]] math::Complex64 EvaluateCpuPupilAmplitude(const CpuPupilQuery& query) noexcept
{
    const float64 phaseFactor = -math::kTau * query.InvWavelengthFocal;
    const float64 cellArea = query.PupilStepMetres * query.PupilStepMetres;
    float64 sumReal = 0.0;
    float64 sumImag = 0.0;
    for (uint32 pupilY = 0; pupilY < query.PupilResolution; ++pupilY)
    {
        const float64 etaMetres = (static_cast<float64>(pupilY) + 0.5) * query.PupilStepMetres - query.RadiusMetres;
        for (uint32 pupilX = 0; pupilX < query.PupilResolution; ++pupilX)
        {
            const float64 xiMetres = (static_cast<float64>(pupilX) + 0.5) * query.PupilStepMetres - query.RadiusMetres;
            if (IsInsideCameraAperturePupil(xiMetres,
                                            etaMetres,
                                            query.RadiusMetres,
                                            query.BladeCount,
                                            query.BladeRotationRadians) == false)
            {
                continue;
            }
            const float64 phase = phaseFactor * (query.SensorXMetres * xiMetres + query.SensorYMetres * etaMetres);
            sumReal += math::Cos(phase);
            sumImag += math::Sin(phase);
        }
    }
    math::Complex64 field{};
    field.Real = sumReal * cellArea;
    field.Imaginary = sumImag * cellArea;
    return field;
}

[[nodiscard]] float64 ComputeRgbLuminance(const math::Vector3& rgb) noexcept
{
    return static_cast<float64>(rgb.X) * LUMINANCE_WEIGHT_R + static_cast<float64>(rgb.Y) * LUMINANCE_WEIGHT_G +
           static_cast<float64>(rgb.Z) * LUMINANCE_WEIGHT_B;
}

[[nodiscard]] bool ArePixelsFinite(BorrowedView<const math::Vector3> pixels) noexcept
{
    for (usize index = 0; index < pixels.GetSize(); ++index)
    {
        if (math::IsFinite(pixels[index]) == false)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] uint32 ComputeGroupCount(uint32 extent, uint32 groupSize) noexcept
{
    return extent == 0 ? 1 : (extent - 1) / groupSize + 1;
}

[[nodiscard]] bool IsAcceptedStatus(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}

template <typename Element>
[[nodiscard]] BorrowedView<const uint8> AsConstBytes(BorrowedView<const Element> view) noexcept
{
    return {reinterpret_cast<const uint8*>(view.GetDataOrNull()), view.GetSize() * sizeof(Element)};
}

[[nodiscard]] Status WaitForWorkload(rhi::DeviceHandle device, rhi::ComputeWorkload& inoutWorkload) noexcept
{
    const uint64 startTicks = time::NowTicks();
    Status status = inoutWorkload.Poll();
    while (status == Status::Pending && time::NowTicks() - startTicks < GPU_COMPLETION_TIMEOUT_NANOSECONDS)
    {
        static_cast<void>(rhi::PollLifetime(device));
        status = inoutWorkload.Poll();
        if (status == Status::Pending)
        {
            threading::SleepFor(GPU_POLL_INTERVAL);
        }
    }
    return status;
}

[[nodiscard]] Status ExecuteAndReadBuffer(rhi::DeviceHandle device,
                                          rhi::SurfaceHandle surface,
                                          rhi::ComputeWorkload& inoutWorkload,
                                          usize readBufferIndex,
                                          uint8* outBytes,
                                          usize totalBytes,
                                          ExecutionTimings& outTimings) noexcept
{
    const uint64 executeStart = time::NowTicks();
    rhi::OrderedGraph graph;
    Status status = inoutWorkload.BuildGraph(graph);
    if (status != Status::Ready)
    {
        return status;
    }
    rhi::GraphReport report;
    status = rhi::CompileOrderedGraph(device, graph, report);
    if (status != Status::Ready)
    {
        static_cast<void>(rhi::DiscardOrderedGraph(device, graph));
        return status;
    }
    rhi::SubmissionToken completion;
    status = rhi::ExecuteOrderedGraph(device, surface, graph, completion);
    while (status == Status::NotReady && time::NowTicks() - executeStart < GPU_COMPLETION_TIMEOUT_NANOSECONDS)
    {
        static_cast<void>(rhi::PollLifetime(device));
        status = rhi::ExecuteOrderedGraph(device, surface, graph, completion);
        if (status == Status::NotReady)
        {
            threading::SleepFor(GPU_POLL_INTERVAL);
        }
    }
    if (status != Status::Ready)
    {
        static_cast<void>(rhi::DiscardOrderedGraph(device, graph));
        return status;
    }
    while (completion.IsNull() == false && time::NowTicks() - executeStart < GPU_COMPLETION_TIMEOUT_NANOSECONDS)
    {
        const Status pollStatus = rhi::GetStatus(device, completion);
        if (pollStatus == Status::Ready)
        {
            break;
        }
        if (pollStatus != Status::Pending)
        {
            return pollStatus;
        }
        threading::SleepFor(GPU_POLL_INTERVAL);
    }
    outTimings.ExecuteNanoseconds = time::NowTicks() - executeStart;

    const uint64 readbackStart = time::NowTicks();
    rhi::BufferHandle readBuffer;
    status = inoutWorkload.GetBuffer(readBufferIndex, readBuffer);
    if (status != Status::Ready)
    {
        return status;
    }
    rhi::LifetimeCapabilities capabilities;
    const usize sliceLimit =
        rhi::GetLifetimeCapabilities(device, capabilities) == Status::Ready && capabilities.TransferBytes != 0
            ? capabilities.TransferBytes
            : FALLBACK_TRANSFER_BYTES;
    usize offset = 0;
    while (offset < totalBytes)
    {
        const usize chunkBytes = math::Min(sliceLimit, totalBytes - offset);
        rhi::ReadbackTicket ticket;
        status = rhi::RequestBufferReadback(device, readBuffer, offset, chunkBytes, ticket);
        while (status == Status::CapacityExceeded &&
               time::NowTicks() - readbackStart < GPU_COMPLETION_TIMEOUT_NANOSECONDS)
        {
            static_cast<void>(rhi::PollLifetime(device));
            status = rhi::RequestBufferReadback(device, readBuffer, offset, chunkBytes, ticket);
            if (status == Status::CapacityExceeded)
            {
                threading::SleepFor(GPU_POLL_INTERVAL);
            }
        }
        if (status != Status::Pending && status != Status::Ready)
        {
            return status;
        }
        while (status == Status::Pending && time::NowTicks() - readbackStart < GPU_COMPLETION_TIMEOUT_NANOSECONDS)
        {
            static_cast<void>(rhi::PollLifetime(device));
            status = rhi::GetStatus(device, ticket);
            if (status == Status::Pending)
            {
                threading::SleepFor(GPU_POLL_INTERVAL);
            }
        }
        if (status != Status::Ready)
        {
            static_cast<void>(rhi::Release(device, ticket));
            return status;
        }
        const Status copyStatus = rhi::CopyReadback(device, ticket, outBytes + offset, chunkBytes);
        static_cast<void>(rhi::Release(device, ticket));
        if (copyStatus != Status::Ready)
        {
            return copyStatus;
        }
        offset += chunkBytes;
    }
    outTimings.ReadbackNanoseconds = time::NowTicks() - readbackStart;
    return Status::Ready;
}

[[nodiscard]] Status ReadSecondBuffer(rhi::DeviceHandle device,
                                      rhi::ComputeWorkload& inoutWorkload,
                                      usize readBufferIndex,
                                      uint8* outBytes,
                                      usize totalBytes,
                                      uint64& inoutReadbackNanoseconds) noexcept
{
    const uint64 readbackStart = time::NowTicks();
    rhi::BufferHandle readBuffer;
    Status status = inoutWorkload.GetBuffer(readBufferIndex, readBuffer);
    if (status != Status::Ready)
    {
        return status;
    }
    rhi::LifetimeCapabilities capabilities;
    const usize sliceLimit =
        rhi::GetLifetimeCapabilities(device, capabilities) == Status::Ready && capabilities.TransferBytes != 0
            ? capabilities.TransferBytes
            : FALLBACK_TRANSFER_BYTES;
    usize offset = 0;
    while (offset < totalBytes)
    {
        const usize chunkBytes = math::Min(sliceLimit, totalBytes - offset);
        rhi::ReadbackTicket ticket;
        status = rhi::RequestBufferReadback(device, readBuffer, offset, chunkBytes, ticket);
        while (status == Status::CapacityExceeded &&
               time::NowTicks() - readbackStart < GPU_COMPLETION_TIMEOUT_NANOSECONDS)
        {
            static_cast<void>(rhi::PollLifetime(device));
            status = rhi::RequestBufferReadback(device, readBuffer, offset, chunkBytes, ticket);
            if (status == Status::CapacityExceeded)
            {
                threading::SleepFor(GPU_POLL_INTERVAL);
            }
        }
        if (status != Status::Pending && status != Status::Ready)
        {
            return status;
        }
        while (status == Status::Pending && time::NowTicks() - readbackStart < GPU_COMPLETION_TIMEOUT_NANOSECONDS)
        {
            static_cast<void>(rhi::PollLifetime(device));
            status = rhi::GetStatus(device, ticket);
            if (status == Status::Pending)
            {
                threading::SleepFor(GPU_POLL_INTERVAL);
            }
        }
        if (status != Status::Ready)
        {
            static_cast<void>(rhi::Release(device, ticket));
            return status;
        }
        const Status copyStatus = rhi::CopyReadback(device, ticket, outBytes + offset, chunkBytes);
        static_cast<void>(rhi::Release(device, ticket));
        if (copyStatus != Status::Ready)
        {
            return copyStatus;
        }
        offset += chunkBytes;
    }
    inoutReadbackNanoseconds += time::NowTicks() - readbackStart;
    return Status::Ready;
}
} // namespace

float64 ComputeCameraAperturePupilArea(float64 radiusMetres, // NOLINT(bugprone-easily-swappable-parameters)
                                       uint32 bladeCount) noexcept
{
    if (IsPositiveFinite(radiusMetres) == false)
    {
        return 0.0;
    }
    if (bladeCount < LUDUS_CAMERA_APERTURE_MIN_POLYGON_BLADES)
    {
        return math::kPi * radiusMetres * radiusMetres;
    }
    const float64 sides = static_cast<float64>(bladeCount);
    return 0.5 * sides * radiusMetres * radiusMetres * math::Sin(math::kTau / sides);
}

bool IsInsideCameraAperturePupil(float64 positionXMetres,
                                 float64 positionYMetres,
                                 float64 radiusMetres, // NOLINT(bugprone-easily-swappable-parameters)
                                 uint32 bladeCount,
                                 float64 bladeRotationRadians) noexcept
{
    if (IsPositiveFinite(radiusMetres) == false || math::IsFinite(positionXMetres) == false ||
        math::IsFinite(positionYMetres) == false || math::IsFinite(bladeRotationRadians) == false)
    {
        return false;
    }
    const float64 radiusSquared = positionXMetres * positionXMetres + positionYMetres * positionYMetres;
    if (radiusSquared > radiusMetres * radiusMetres)
    {
        return false;
    }
    if (bladeCount < LUDUS_CAMERA_APERTURE_MIN_POLYGON_BLADES)
    {
        return true;
    }
    const float64 cosRotation = math::Cos(bladeRotationRadians);
    const float64 sinRotation = math::Sin(bladeRotationRadians);
    const float64 localX = positionXMetres * cosRotation + positionYMetres * sinRotation;
    const float64 localY = -positionXMetres * sinRotation + positionYMetres * cosRotation;
    const float64 sectorAngle = math::kTau / static_cast<float64>(bladeCount);
    const float64 apothem = radiusMetres * math::Cos(0.5 * sectorAngle);
    for (uint32 edgeIndex = 0; edgeIndex < bladeCount; ++edgeIndex)
    {
        const float64 normalAngle = (static_cast<float64>(edgeIndex) + 0.5) * sectorAngle;
        const float64 distance = localX * math::Cos(normalAngle) + localY * math::Sin(normalAngle);
        if (distance > apothem)
        {
            return false;
        }
    }
    return true;
}

bool ResolveCameraApertureGeometry(const CameraApertureSettings& settings,
                                   uint32 width,
                                   uint32 height,
                                   CameraApertureGeometry& outGeometry,
                                   CameraApertureValidation& outValidation) noexcept
{
    if (width == 0 || height == 0 || width > MAX_CAMERA_APERTURE_IMAGE_EXTENT ||
        height > MAX_CAMERA_APERTURE_IMAGE_EXTENT)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::InvalidExtent,
                      "Capture extent must be between 1 and 4096 pixels per axis. Resize the capture target.");
        return false;
    }
    if (math::IsFinite(settings.ApertureDiameterMetres) == false ||
        math::IsFinite(settings.FocalLengthMetres) == false || math::IsFinite(settings.GateWidthMetres) == false ||
        math::IsFinite(settings.GateHeightMetres) == false || math::IsFinite(settings.BladeRotationRadians) == false ||
        math::IsFinite(settings.FocusDistanceMetres) == false ||
        math::IsFinite(settings.SensorWavelengthMetres) == false ||
        math::IsFinite(settings.SceneComparisonWavelengthMetres) == false)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::NonFiniteInput,
                      "Camera aperture settings contain a nonfinite value. Supply finite physical dimensions.");
        return false;
    }
    if (settings.Mode == CameraApertureMode::Bypass || settings.ApertureDiameterMetres == 0.0)
    {
        if (settings.ApertureDiameterMetres < 0.0)
        {
            SetValidation(outValidation,
                          CameraApertureProblem::InvalidAperture,
                          "Aperture diameter cannot be negative. Set it to 0 for pinhole bypass or a positive metre "
                          "diameter.");
            return false;
        }
        CameraApertureGeometry bypassGeometry;
        bypassGeometry.Width = width;
        bypassGeometry.Height = height;
        if (settings.GateWidthMetres > 0.0)
        {
            bypassGeometry.PixelPitchXMetres = settings.GateWidthMetres / static_cast<float64>(width);
        }
        if (settings.GateHeightMetres > 0.0)
        {
            bypassGeometry.PixelPitchYMetres = settings.GateHeightMetres / static_cast<float64>(height);
        }
        bypassGeometry.PixelAreaSquareMetres = bypassGeometry.PixelPitchXMetres * bypassGeometry.PixelPitchYMetres;
        outGeometry = bypassGeometry;
        ClearValidation(outValidation);
        return true;
    }
    if (static_cast<uint32>(settings.Mode) > LUDUS_CAMERA_APERTURE_MODE_EQUAL_PHASE_CONTROL)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::InvalidSampling,
                      "Unknown camera aperture mode. Select Bypass, IntensityMean, RandomizedPhaseEnsemble or "
                      "EqualPhaseControl.");
        return false;
    }
    if (settings.ApertureDiameterMetres < 0.0)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::InvalidAperture,
                      "Aperture diameter must be positive when diffraction is active, or 0 to select pinhole bypass.");
        return false;
    }
    if (settings.FocalLengthMetres <= 0.0)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::InvalidFocalLength,
                      "Physical focal length must be positive in metres. Enable physical camera settings or set Mode "
                      "to Bypass.");
        return false;
    }
    if (settings.GateWidthMetres <= 0.0 || settings.GateHeightMetres <= 0.0)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::InvalidGate,
                      "Fitted sensor gate width and height must be positive in metres. Set physical camera sensor "
                      "dimensions or switch Mode to Bypass.");
        return false;
    }
    if (settings.SensorWavelengthMetres < MIN_CAMERA_APERTURE_WAVELENGTH_METRES ||
        settings.SensorWavelengthMetres > MAX_CAMERA_APERTURE_WAVELENGTH_METRES)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::InvalidWavelength,
                      "Physical sensor wavelength must lie in [100 nm, 10 um] (metres). Keep any scaled scene "
                      "comparison wavelength in SceneComparisonWavelengthMetres.");
        return false;
    }
    if (settings.BladeCount != LUDUS_CAMERA_APERTURE_CIRCLE_BLADES &&
        settings.BladeCount != LUDUS_CAMERA_APERTURE_HEXAGON_BLADES)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::UnsupportedBladeCount,
                      "This in-focus profile admits circular (0 blades) and regular hexagonal (6 blades) pupils only. "
                      "Change aperture blades to 0 or 6, or set Mode to Bypass.");
        return false;
    }
    if (settings.PupilResolution == 0 || settings.PupilResolution > MAX_CAMERA_APERTURE_PUPIL_RESOLUTION ||
        settings.KernelRadiusPixels == 0 || settings.KernelRadiusPixels > MAX_CAMERA_APERTURE_KERNEL_RADIUS ||
        settings.PixelSubsamples == 0 || settings.PixelSubsamples > MAX_CAMERA_APERTURE_SUBSAMPLES)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::InvalidSampling,
                      "Sampling must satisfy PupilResolution in [1, 256], KernelRadiusPixels in [1, 64] and "
                      "PixelSubsamples in [1, 8].");
        return false;
    }
    if (settings.Mode == CameraApertureMode::RandomizedPhaseEnsemble &&
        (settings.RealizationCount == 0 || settings.RealizationCount > MAX_CAMERA_APERTURE_REALIZATIONS))
    {
        SetValidation(outValidation,
                      CameraApertureProblem::InvalidRealizations,
                      "RandomizedPhaseEnsemble requires RealizationCount in [1, 4096]. Reduce realization count or "
                      "use IntensityMean.");
        return false;
    }
    if ((settings.Mode == CameraApertureMode::RandomizedPhaseEnsemble ||
         settings.Mode == CameraApertureMode::EqualPhaseControl) &&
        settings.PixelSubsamples > 1)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::InvalidSampling,
                      "Ensemble and equal-phase modes propagate pixel-center complex amplitudes and require "
                      "PixelSubsamples == 1. Use IntensityMean for subpixel-integrated PSFs, or increase capture "
                      "resolution / tighten gate dimensions.");
        return false;
    }
    CameraApertureGeometry geometry;
    geometry.Width = width;
    geometry.Height = height;
    geometry.ApertureRadiusMetres = settings.ApertureDiameterMetres * 0.5;
    geometry.FNumber = settings.FocalLengthMetres / settings.ApertureDiameterMetres;
    geometry.PupilAreaSquareMetres = ComputeCameraAperturePupilArea(geometry.ApertureRadiusMetres, settings.BladeCount);
    geometry.PixelPitchXMetres = settings.GateWidthMetres / static_cast<float64>(width);
    geometry.PixelPitchYMetres = settings.GateHeightMetres / static_cast<float64>(height);
    geometry.PixelAreaSquareMetres = geometry.PixelPitchXMetres * geometry.PixelPitchYMetres;
    geometry.AiryFirstMinimumMetres = AIRY_FIRST_MINIMUM_FACTOR * settings.SensorWavelengthMetres * geometry.FNumber;
    geometry.AiryFirstMinimumPixelsX = geometry.AiryFirstMinimumMetres / geometry.PixelPitchXMetres;
    geometry.AiryFirstMinimumPixelsY = geometry.AiryFirstMinimumMetres / geometry.PixelPitchYMetres;
    const float64 wavelengthFocal = settings.SensorWavelengthMetres * settings.FocalLengthMetres;
    geometry.ParsevalEnergyScale = geometry.PupilAreaSquareMetres * wavelengthFocal * wavelengthFocal;
    const float64 pupilStep = settings.ApertureDiameterMetres / static_cast<float64>(settings.PupilResolution);
    const float64 maxSensorOffsetX =
        (static_cast<float64>(settings.KernelRadiusPixels) + 0.5) * geometry.PixelPitchXMetres;
    const float64 maxSensorOffsetY =
        (static_cast<float64>(settings.KernelRadiusPixels) + 0.5) * geometry.PixelPitchYMetres;
    geometry.PupilPhaseStepX = math::kTau * pupilStep * maxSensorOffsetX / wavelengthFocal;
    geometry.PupilPhaseStepY = math::kTau * pupilStep * maxSensorOffsetY / wavelengthFocal;
    if (IsPositiveFinite(geometry.ParsevalEnergyScale) == false || math::IsFinite(geometry.PupilPhaseStepX) == false ||
        math::IsFinite(geometry.PupilPhaseStepY) == false)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::NonFiniteInput,
                      "Derived pupil normalization or phase step overflowed. Check focal length, aperture diameter "
                      "and wavelength units (all metres).");
        return false;
    }
    if (geometry.PupilPhaseStepX > MAX_PUPIL_PHASE_STEP_RADIANS ||
        geometry.PupilPhaseStepY > MAX_PUPIL_PHASE_STEP_RADIANS)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::PhaseUndersampling,
                      "Pupil quadrature cell phase step exceeds pi/2 at the kernel corner. Increase PupilResolution "
                      "or reduce KernelRadiusPixels.");
        return false;
    }
    const float64 subpixelSpacingX = geometry.PixelPitchXMetres / static_cast<float64>(settings.PixelSubsamples);
    const float64 subpixelSpacingY = geometry.PixelPitchYMetres / static_cast<float64>(settings.PixelSubsamples);
    const float64 intensityNyquistSpacing = 0.5 * settings.SensorWavelengthMetres * geometry.FNumber;
    if (subpixelSpacingX > intensityNyquistSpacing || subpixelSpacingY > intensityNyquistSpacing)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::InvalidSampling,
                      "Sensor subpixel spacing exceeds the optical intensity Nyquist limit (lambda * fNumber / 2). "
                      "Increase PixelSubsamples, increase capture resolution, or tighten gate dimensions.");
        return false;
    }
    outGeometry = geometry;
    ClearValidation(outValidation);
    return true;
}

bool ShouldResetCameraApertureHistory(const CameraApertureHistoryKey& previous,
                                      const CameraApertureHistoryKey& current) noexcept
{
    return (previous == current) == false;
}

float64 EvaluateAiryDiskIntensity(float64 radiusMetres,
                                  float64 wavelengthMetres,
                                  float64 fNumber,
                                  float64* outEncircledEnergyOrNull) noexcept
{
    if (math::IsFinite(radiusMetres) == false || radiusMetres < 0.0 || IsPositiveFinite(wavelengthMetres) == false ||
        IsPositiveFinite(fNumber) == false)
    {
        if (outEncircledEnergyOrNull != nullptr)
        {
            *outEncircledEnergyOrNull = 0.0;
        }
        return 0.0;
    }
    const float64 u = math::kPi * radiusMetres / (wavelengthMetres * fNumber);
    if (u == 0.0)
    {
        if (outEncircledEnergyOrNull != nullptr)
        {
            *outEncircledEnergyOrNull = 0.0;
        }
        return 1.0;
    }
    float64 j0 = 0.0;
    float64 j1 = 0.0;
    EvaluateBesselJ0J1(u, j0, j1);
    if (outEncircledEnergyOrNull != nullptr)
    {
        *outEncircledEnergyOrNull = math::Clamp(1.0 - j0 * j0 - j1 * j1, 0.0, 1.0);
    }
    const float64 amplitude = 2.0 * j1 / u;
    return amplitude * amplitude;
}

bool EvaluateRegularPolygonFraunhoferField(float64 radiusMetres,
                                           uint32 bladeCount,
                                           float64 bladeRotationRadians,
                                           float64 sensorXMetres,
                                           float64 sensorYMetres,
                                           float64 wavelengthMetres,
                                           float64 focalLengthMetres,
                                           float64& outReal, // NOLINT(bugprone-easily-swappable-parameters)
                                           float64& outImaginary) noexcept
{
    if (IsPositiveFinite(radiusMetres) == false || bladeCount < LUDUS_CAMERA_APERTURE_MIN_POLYGON_BLADES ||
        math::IsFinite(bladeRotationRadians) == false || math::IsFinite(sensorXMetres) == false ||
        math::IsFinite(sensorYMetres) == false || IsPositiveFinite(wavelengthMetres) == false ||
        IsPositiveFinite(focalLengthMetres) == false)
    {
        return false;
    }
    const float64 waveScale = -math::kTau / (wavelengthMetres * focalLengthMetres);
    const float64 kx = waveScale * sensorXMetres;
    const float64 ky = waveScale * sensorYMetres;
    const float64 kSquared = kx * kx + ky * ky;
    if (kSquared < POLYGON_ZERO_K_SQUARED)
    {
        outReal = ComputeCameraAperturePupilArea(radiusMetres, bladeCount);
        outImaginary = 0.0;
        return true;
    }
    const float64 sectorAngle = math::kTau / static_cast<float64>(bladeCount);
    float64 sumReal = 0.0;
    float64 sumImag = 0.0;
    for (uint32 edgeIndex = 0; edgeIndex < bladeCount; ++edgeIndex)
    {
        const float64 angleA = bladeRotationRadians + static_cast<float64>(edgeIndex) * sectorAngle;
        const float64 angleB = bladeRotationRadians + static_cast<float64>(edgeIndex + 1) * sectorAngle;
        const float64 ax = radiusMetres * math::Cos(angleA);
        const float64 ay = radiusMetres * math::Sin(angleA);
        const float64 bx = radiusMetres * math::Cos(angleB);
        const float64 by = radiusMetres * math::Sin(angleB);
        const float64 edgeX = bx - ax;
        const float64 edgeY = by - ay;
        const float64 normalX = edgeY;
        const float64 normalY = -edgeX;
        const float64 midX = 0.5 * (ax + bx);
        const float64 midY = 0.5 * (ay + by);
        const float64 dotNormal = kx * normalX + ky * normalY;
        const float64 dotEdgeHalf = 0.5 * (kx * edgeX + ky * edgeY);
        const float64 dotMid = kx * midX + ky * midY;
        const float64 weight = dotNormal * EvaluateSinc(dotEdgeHalf);
        sumReal += weight * math::Cos(dotMid);
        sumImag += weight * math::Sin(dotMid);
    }
    // Divide by (i * kSquared): (r + i*m) / (i * s) = (m - i*r) / s.
    const float64 invKSquared = 1.0 / kSquared;
    const float64 real = sumImag * invKSquared;
    const float64 imag = -sumReal * invKSquared;
    if (math::IsFinite(real) == false || math::IsFinite(imag) == false)
    {
        return false;
    }
    outReal = real;
    outImaginary = imag;
    return true;
}

bool BuildCameraAperturePsf(const CameraApertureSettings& settings,
                            uint32 width,
                            uint32 height,
                            CameraAperturePsf& outPsf,
                            CameraApertureValidation& outValidation) noexcept
{
    if (settings.Mode == CameraApertureMode::Bypass || settings.ApertureDiameterMetres == 0.0)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::InvalidAperture,
                      "Cannot build a diffraction PSF while Mode is Bypass or aperture diameter is 0.");
        return false;
    }
    CameraApertureGeometry geometry;
    if (ResolveCameraApertureGeometry(settings, width, height, geometry, outValidation) == false)
    {
        return false;
    }
    const uint32 kernelSide = settings.KernelRadiusPixels * 2 + 1;
    usize kernelCount = 0;
    usize scratchBytes = 0;
    if (foundation::TryMultiply(usize{kernelSide}, usize{kernelSide}, kernelCount) == false ||
        foundation::TryMultiply(kernelCount, sizeof(float64) * RGB_CHANNEL_COUNT, scratchBytes) == false)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::ScratchBudgetExceeded,
                      "PSF kernel byte size overflowed. Reduce KernelRadiusPixels.");
        return false;
    }
    if (scratchBytes > settings.ScratchByteBudget)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::ScratchBudgetExceeded,
                      "PSF kernel scratch exceeds ScratchByteBudget. Reduce KernelRadiusPixels or raise the budget.");
        return false;
    }
    CameraAperturePsf psf;
    psf.KernelRadius = settings.KernelRadiusPixels;
    psf.KernelSide = kernelSide;
    psf.Geometry = geometry;
    psf.PeakScratchBytes = scratchBytes;
    if (psf.AmplitudeReal.TryResize(kernelCount) == false || psf.AmplitudeImaginary.TryResize(kernelCount) == false ||
        psf.Intensity.TryResize(kernelCount) == false)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::OutOfMemory,
                      "Host allocation failed for the camera aperture PSF. Reduce KernelRadiusPixels.");
        return false;
    }
    const float64 invWavelengthFocal = 1.0 / (settings.SensorWavelengthMetres * settings.FocalLengthMetres);
    const float64 pupilStep = settings.ApertureDiameterMetres / static_cast<float64>(settings.PupilResolution);
    const float64 sqrtPixelArea = math::Sqrt(geometry.PixelAreaSquareMetres);
    const float64 invSqrtParseval = 1.0 / math::Sqrt(geometry.ParsevalEnergyScale);
    const float64 invSubsamples = 1.0 / static_cast<float64>(settings.PixelSubsamples);
    const float64 subsampleCount =
        static_cast<float64>(settings.PixelSubsamples) * static_cast<float64>(settings.PixelSubsamples);
    const int32 radius = static_cast<int32>(settings.KernelRadiusPixels);

    float64 retainedEnergy = 0.0;
    for (uint32 ky = 0; ky < kernelSide; ++ky)
    {
        const float64 offsetY = static_cast<float64>(static_cast<int32>(ky) - radius);
        for (uint32 kx = 0; kx < kernelSide; ++kx)
        {
            const float64 offsetX = static_cast<float64>(static_cast<int32>(kx) - radius);
            const CpuPupilQuery centerQuery
            {
                .SensorXMetres = offsetX * geometry.PixelPitchXMetres,
                .SensorYMetres = offsetY * geometry.PixelPitchYMetres,
                .RadiusMetres = geometry.ApertureRadiusMetres,
                .BladeRotationRadians = settings.BladeRotationRadians,
                .InvWavelengthFocal = invWavelengthFocal,
                .PupilStepMetres = pupilStep,
                .PupilResolution = settings.PupilResolution,
                .BladeCount = settings.BladeCount,
            };
            const math::Complex64 centerField = EvaluateCpuPupilAmplitude(centerQuery);
            const float64 ampScale = sqrtPixelArea * invSqrtParseval;
            const float64 normReal = centerField.Real * ampScale;
            const float64 normImag = centerField.Imaginary * ampScale;
            float64 intensity = 0.0;
            if (settings.PixelSubsamples <= 1)
            {
                intensity = normReal * normReal + normImag * normImag;
            }
            else
            {
                float64 intensitySum = 0.0;
                for (uint32 sy = 0; sy < settings.PixelSubsamples; ++sy)
                {
                    const float64 fracY = (static_cast<float64>(sy) + 0.5) * invSubsamples - 0.5;
                    const float64 sampleY = (offsetY + fracY) * geometry.PixelPitchYMetres;
                    for (uint32 sx = 0; sx < settings.PixelSubsamples; ++sx)
                    {
                        const float64 fracX = (static_cast<float64>(sx) + 0.5) * invSubsamples - 0.5;
                        const float64 sampleX = (offsetX + fracX) * geometry.PixelPitchXMetres;
                        const CpuPupilQuery sampleQuery
                        {
                            .SensorXMetres = sampleX,
                            .SensorYMetres = sampleY,
                            .RadiusMetres = geometry.ApertureRadiusMetres,
                            .BladeRotationRadians = settings.BladeRotationRadians,
                            .InvWavelengthFocal = invWavelengthFocal,
                            .PupilStepMetres = pupilStep,
                            .PupilResolution = settings.PupilResolution,
                            .BladeCount = settings.BladeCount,
                        };
                        const math::Complex64 sampleField = EvaluateCpuPupilAmplitude(sampleQuery);
                        intensitySum += math::ComputeComplexSquaredMagnitude(sampleField);
                    }
                }
                intensity =
                    (intensitySum / subsampleCount) * (geometry.PixelAreaSquareMetres / geometry.ParsevalEnergyScale);
            }
            if (intensity > 1.0 + MAX_UNIT_TAP_TOLERANCE)
            {
                SetValidation(outValidation,
                              CameraApertureProblem::InvalidSampling,
                              "Normalized PSF tap weight exceeded 1.0 due to sensor undersampling. Increase "
                              "PixelSubsamples or capture resolution.");
                return false;
            }
            const usize kernelIndex = usize{ky} * kernelSide + kx;
            psf.AmplitudeReal[kernelIndex] = normReal;
            psf.AmplitudeImaginary[kernelIndex] = normImag;
            psf.Intensity[kernelIndex] = intensity;
            retainedEnergy += intensity;
        }
    }
    psf.KernelRetainedEnergy = retainedEnergy;
    psf.KernelTruncatedEnergy = math::Max(0.0, 1.0 - retainedEnergy);
    outPsf = foundation::Move(psf);
    ClearValidation(outValidation);
    return true;
}

bool ConvolveCameraApertureLinear(const CameraAperturePsf& psf,
                                  BorrowedView<const math::Vector3> inputRgb,
                                  uint32 width,
                                  uint32 height,
                                  Array<math::Vector3>& outOutputRgb,
                                  CameraApertureMetrics& outMetrics,
                                  CameraApertureValidation& outValidation) noexcept
{
    usize pixelCount = 0;
    if (width == 0 || height == 0 || foundation::TryMultiply(usize{width}, usize{height}, pixelCount) == false ||
        inputRgb.GetSize() != pixelCount || ArePixelsFinite(inputRgb) == false)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::InvalidInputBuffer,
                      "Input linear RGB buffer must have width * height finite pixels.");
        return false;
    }
    const uint32 expectedSide = psf.KernelRadius * 2 + 1;
    if (psf.KernelSide != expectedSide || psf.Intensity.GetSize() != usize{expectedSide} * expectedSide)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::InvalidSampling,
                      "Supplied PSF kernel dimensions are inconsistent. Rebuild the PSF before convolving.");
        return false;
    }
    const uint64 startTicks = time::NowTicks();
    Array<math::Vector3> output;
    if (output.TryResize(pixelCount) == false)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::OutOfMemory,
                      "Host allocation failed for the filtered linear output image.");
        return false;
    }
    const int32 radius = static_cast<int32>(psf.KernelRadius);
    const int32 widthSigned = static_cast<int32>(width);
    const int32 heightSigned = static_cast<int32>(height);
    const float64 pixelArea = psf.Geometry.PixelAreaSquareMetres > 0.0 ? psf.Geometry.PixelAreaSquareMetres : 1.0;

    float64 inputEnergy = 0.0;
    float64 outputFrameEnergy = 0.0;
    float64 frameEdgeLossEnergy = 0.0;

    for (uint32 outputY = 0; outputY < height; ++outputY)
    {
        const int32 outYSigned = static_cast<int32>(outputY);
        for (uint32 outputX = 0; outputX < width; ++outputX)
        {
            const int32 outXSigned = static_cast<int32>(outputX);
            float64 sumR = 0.0;
            float64 sumG = 0.0;
            float64 sumB = 0.0;
            float64 outOfFrameWeight = 0.0;
            for (uint32 ky = 0; ky < psf.KernelSide; ++ky)
            {
                const int32 dy = static_cast<int32>(ky) - radius;
                const int32 sourceY = outYSigned - dy;
                const int32 destY = outYSigned + dy;
                const bool isSourceYInside = sourceY >= 0 && sourceY < heightSigned;
                const bool isDestYOutside = destY < 0 || destY >= heightSigned;
                for (uint32 kx = 0; kx < psf.KernelSide; ++kx)
                {
                    const int32 dx = static_cast<int32>(kx) - radius;
                    const float64 weight = psf.Intensity[usize{ky} * psf.KernelSide + kx];
                    const int32 sourceX = outXSigned - dx;
                    if (isSourceYInside == true && sourceX >= 0 && sourceX < widthSigned)
                    {
                        const math::Vector3& source =
                            inputRgb[usize{static_cast<uint32>(sourceY)} * width + static_cast<uint32>(sourceX)];
                        sumR += static_cast<float64>(source.X) * weight;
                        sumG += static_cast<float64>(source.Y) * weight;
                        sumB += static_cast<float64>(source.Z) * weight;
                    }
                    const int32 destX = outXSigned + dx;
                    if (isDestYOutside == true || destX < 0 || destX >= widthSigned)
                    {
                        outOfFrameWeight += weight;
                    }
                }
            }
            const usize pixelIndex = usize{outputY} * width + outputX;
            const math::Vector3 filtered{static_cast<float32>(sumR),
                                         static_cast<float32>(sumG),
                                         static_cast<float32>(sumB)};
            output[pixelIndex] = filtered;
            const float64 ownLuminance = ComputeRgbLuminance(inputRgb[pixelIndex]);
            inputEnergy += ownLuminance * pixelArea;
            outputFrameEnergy += ComputeRgbLuminance(filtered) * pixelArea;
            frameEdgeLossEnergy += ownLuminance * outOfFrameWeight * pixelArea;
        }
    }
    CameraApertureMetrics metrics;
    metrics.InputEnergy = inputEnergy;
    metrics.OutputFrameEnergy = outputFrameEnergy;
    metrics.FrameEdgeLossEnergy = frameEdgeLossEnergy;
    metrics.FrameEdgeLossFraction = inputEnergy > 0.0 ? frameEdgeLossEnergy / inputEnergy : 0.0;
    metrics.KernelRetainedEnergy = psf.KernelRetainedEnergy;
    metrics.KernelTruncatedEnergy = psf.KernelTruncatedEnergy;
    metrics.ExecuteNanoseconds = time::NowTicks() - startTicks;
    metrics.PeakScratchBytes = psf.PeakScratchBytes + static_cast<uint64>(pixelCount) * sizeof(math::Vector3);
    metrics.HostOutputBytes = static_cast<uint64>(pixelCount) * sizeof(math::Vector3);
    metrics.RealizationCount = 1;
    metrics.OutputIdentity = ComputeCameraApertureOutputIdentity({output.GetData(), output.GetSize()});

    outOutputRgb = foundation::Move(output);
    outMetrics = metrics;
    ClearValidation(outValidation);
    return true;
}

bool EvaluateCameraApertureEnsembleCpu(const CameraApertureSettings& settings,
                                       const CameraAperturePsf& psf,
                                       BorrowedView<const math::Vector3> inputRgb,
                                       uint32 width,
                                       uint32 height,
                                       Array<math::Vector3>& outMeanRgb, // NOLINT(bugprone-easily-swappable-parameters)
                                       Array<math::Vector3>& outVarianceRgb,
                                       CameraApertureMetrics& outMetrics,
                                       CameraApertureValidation& outValidation) noexcept
{
    if (settings.Mode != CameraApertureMode::RandomizedPhaseEnsemble &&
        settings.Mode != CameraApertureMode::EqualPhaseControl)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::InvalidSampling,
                      "Ensemble evaluation requires Mode RandomizedPhaseEnsemble or EqualPhaseControl.");
        return false;
    }
    if (settings.PixelSubsamples > 1)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::InvalidSampling,
                      "Ensemble and equal-phase modes propagate pixel-center complex amplitudes and require "
                      "PixelSubsamples == 1. Use IntensityMean for subpixel-integrated PSFs, or increase capture "
                      "resolution / tighten gate dimensions.");
        return false;
    }
    usize pixelCount = 0;
    if (width == 0 || height == 0 || foundation::TryMultiply(usize{width}, usize{height}, pixelCount) == false ||
        inputRgb.GetSize() != pixelCount || ArePixelsFinite(inputRgb) == false)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::InvalidInputBuffer,
                      "Input linear RGB buffer must have width * height finite pixels.");
        return false;
    }
    const uint32 activeRealizations =
        settings.Mode == CameraApertureMode::EqualPhaseControl ? 1u : settings.RealizationCount;
    if (activeRealizations == 0 || activeRealizations > MAX_CAMERA_APERTURE_REALIZATIONS)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::InvalidRealizations,
                      "RealizationCount must be in [1, 4096].");
        return false;
    }
    math::RandomKey randomKey{};
    if (settings.Mode == CameraApertureMode::RandomizedPhaseEnsemble &&
        math::TryMakeRandomKey(settings.Seed, LUDUS_CAMERA_APERTURE_RANDOM_DOMAIN, randomKey) !=
            math::MathStatus::Success)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::InvalidSampling,
                      "Failed to derive the Philox4x32-10 random key from Seed.");
        return false;
    }
    const uint64 startTicks = time::NowTicks();
    Array<math::Vector3> meanOutput;
    Array<math::Vector3> varianceOutput;
    if (meanOutput.TryResize(pixelCount) == false || varianceOutput.TryResize(pixelCount) == false)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::OutOfMemory,
                      "Host allocation failed for ensemble mean and variance images.");
        return false;
    }
    const int32 radius = static_cast<int32>(psf.KernelRadius);
    const int32 widthSigned = static_cast<int32>(width);
    const int32 heightSigned = static_cast<int32>(height);
    const bool isEqualPhase = settings.Mode == CameraApertureMode::EqualPhaseControl;
    const float64 pixelArea = psf.Geometry.PixelAreaSquareMetres > 0.0 ? psf.Geometry.PixelAreaSquareMetres : 1.0;

    float64 inputEnergy = 0.0;
    float64 outputFrameEnergy = 0.0;
    for (usize index = 0; index < pixelCount; ++index)
    {
        inputEnergy += ComputeRgbLuminance(inputRgb[index]) * pixelArea;
    }

    for (uint32 outputY = 0; outputY < height; ++outputY)
    {
        const int32 outYSigned = static_cast<int32>(outputY);
        for (uint32 outputX = 0; outputX < width; ++outputX)
        {
            const int32 outXSigned = static_cast<int32>(outputX);
            StaticArray<float64, RGB_CHANNEL_COUNT> mean{{0.0, 0.0, 0.0}};
            StaticArray<float64, RGB_CHANNEL_COUNT> m2{{0.0, 0.0, 0.0}};

            for (uint32 realization = 0; realization < activeRealizations; ++realization)
            {
                StaticArray<math::Complex64, RGB_CHANNEL_COUNT> field{{{0.0, 0.0}, {0.0, 0.0}, {0.0, 0.0}}};
                for (uint32 ky = 0; ky < psf.KernelSide; ++ky)
                {
                    const int32 dy = static_cast<int32>(ky) - radius;
                    const int32 sourceY = outYSigned - dy;
                    if (sourceY < 0 || sourceY >= heightSigned)
                    {
                        continue;
                    }
                    for (uint32 kx = 0; kx < psf.KernelSide; ++kx)
                    {
                        const int32 dx = static_cast<int32>(kx) - radius;
                        const int32 sourceX = outXSigned - dx;
                        if (sourceX < 0 || sourceX >= widthSigned)
                        {
                            continue;
                        }
                        const usize sourceIndex =
                            usize{static_cast<uint32>(sourceY)} * width + static_cast<uint32>(sourceX);
                        const math::Vector3& input = inputRgb[sourceIndex];
                        const float64 energyR = math::Max(static_cast<float64>(input.X), 0.0);
                        const float64 energyG = math::Max(static_cast<float64>(input.Y), 0.0);
                        const float64 energyB = math::Max(static_cast<float64>(input.Z), 0.0);
                        if (energyR == 0.0 && energyG == 0.0 && energyB == 0.0)
                        {
                            continue;
                        }
                        math::Complex64 phasor{1.0, 0.0};
                        if (isEqualPhase == false)
                        {
                            const math::RandomAddress address{static_cast<uint64>(sourceIndex), realization, 0};
                            const float64 phi =
                                math::kTau * static_cast<float64>(math::SampleFloat01(randomKey, address));
                            phasor = {math::Cos(phi), math::Sin(phi)};
                        }
                        const usize kernelIndex = usize{ky} * psf.KernelSide + kx;
                        const math::Complex64 kernelField{psf.AmplitudeReal[kernelIndex],
                                                          psf.AmplitudeImaginary[kernelIndex]};
                        const math::Complex64 propagated = math::MultiplyComplex(phasor, kernelField);
                        const float64 ampR = math::Sqrt(energyR);
                        const float64 ampG = math::Sqrt(energyG);
                        const float64 ampB = math::Sqrt(energyB);
                        field[0] = math::AddComplex(field[0], math::ScaleComplex(propagated, ampR));
                        field[1] = math::AddComplex(field[1], math::ScaleComplex(propagated, ampG));
                        field[2] = math::AddComplex(field[2], math::ScaleComplex(propagated, ampB));
                    }
                }
                const float64 count = static_cast<float64>(realization + 1);
                for (usize channel = 0; channel < RGB_CHANNEL_COUNT; ++channel)
                {
                    const float64 sample = math::ComputeComplexSquaredMagnitude(field[channel]);
                    const float64 delta = sample - mean[channel];
                    mean[channel] += delta / count;
                    const float64 delta2 = sample - mean[channel];
                    m2[channel] += delta * delta2;
                }
            }
            const usize pixelIndex = usize{outputY} * width + outputX;
            const math::Vector3 meanValue{static_cast<float32>(mean[0]),
                                          static_cast<float32>(mean[1]),
                                          static_cast<float32>(mean[2])};
            meanOutput[pixelIndex] = meanValue;
            outputFrameEnergy += ComputeRgbLuminance(meanValue) * pixelArea;
            const float64 divisor = activeRealizations > 1 ? static_cast<float64>(activeRealizations - 1) : 1.0;
            varianceOutput[pixelIndex] = activeRealizations > 1 ? math::Vector3{static_cast<float32>(m2[0] / divisor),
                                                                                static_cast<float32>(m2[1] / divisor),
                                                                                static_cast<float32>(m2[2] / divisor)}
                                                                : math::Vector3{0.0F, 0.0F, 0.0F};
        }
    }

    CameraApertureMetrics metrics;
    metrics.InputEnergy = inputEnergy;
    metrics.OutputFrameEnergy = outputFrameEnergy;
    metrics.KernelRetainedEnergy = psf.KernelRetainedEnergy;
    metrics.KernelTruncatedEnergy = psf.KernelTruncatedEnergy;
    metrics.ExecuteNanoseconds = time::NowTicks() - startTicks;
    metrics.PeakScratchBytes = psf.PeakScratchBytes + static_cast<uint64>(pixelCount) * sizeof(math::Vector3) * 2;
    metrics.HostOutputBytes = static_cast<uint64>(pixelCount) * sizeof(math::Vector3) * 2;
    metrics.Seed = settings.Seed;
    metrics.RealizationCount = activeRealizations;
    metrics.OutputIdentity = ComputeCameraApertureOutputIdentity({meanOutput.GetData(), meanOutput.GetSize()});

    outMeanRgb = foundation::Move(meanOutput);
    outVarianceRgb = foundation::Move(varianceOutput);
    outMetrics = metrics;
    ClearValidation(outValidation);
    return true;
}

uint64 ComputeCameraApertureOutputIdentity(BorrowedView<const math::Vector3> pixels) noexcept
{
    uint64 hash = FNV1A_OFFSET_BASIS;
    const uint8* bytesOrNull = reinterpret_cast<const uint8*>(pixels.GetDataOrNull());
    const usize byteCount = pixels.GetSize() * sizeof(math::Vector3);
    if (bytesOrNull == nullptr)
    {
        return hash;
    }
    for (usize index = 0; index < byteCount; ++index)
    {
        hash ^= uint64{bytesOrNull[index]};
        hash *= FNV1A_PRIME;
    }
    return hash;
}

struct CameraApertureGpuSession::State final
{
    bool HasOutput = false;
    bool DidResetHistory = false;
    bool HasCachedPsf = false;
    rhi::DeviceHandle PsfDevice{};
    CameraApertureHistoryKey CachedPsfKey{};
    CameraApertureHistoryKey AcceptedKey{};
    rhi::ComputeWorkload PsfWorkload;
    Array<math::Vector4> PsfHost;
    Array<math::Vector3> Output;
    Array<math::Vector3> Variance;
    CameraApertureGeometry Geometry{};
    CameraApertureMetrics Metrics{};

    void ClearPsfCache() noexcept
    {
        PsfWorkload.Reset();
        PsfHost.Clear();
        PsfDevice = {};
        CachedPsfKey = {};
        HasCachedPsf = false;
    }

    void ClearAll() noexcept
    {
        ClearPsfCache();
        Output.Clear();
        Variance.Clear();
        AcceptedKey = {};
        Geometry = {};
        Metrics = {};
        HasOutput = false;
        DidResetHistory = false;
    }

    [[nodiscard]] bool IsPsfCacheReusable(rhi::DeviceHandle device, const CameraApertureHistoryKey& key) const noexcept
    {
        if (HasCachedPsf == false || PsfDevice != device)
        {
            return false;
        }
        const CameraApertureSettings& cached = CachedPsfKey.Settings;
        const CameraApertureSettings& candidate = key.Settings;
        return CachedPsfKey.Width == key.Width && CachedPsfKey.Height == key.Height &&
               cached.ApertureDiameterMetres == candidate.ApertureDiameterMetres &&
               cached.FocalLengthMetres == candidate.FocalLengthMetres &&
               cached.GateWidthMetres == candidate.GateWidthMetres &&
               cached.GateHeightMetres == candidate.GateHeightMetres && cached.BladeCount == candidate.BladeCount &&
               cached.BladeRotationRadians == candidate.BladeRotationRadians &&
               cached.SensorWavelengthMetres == candidate.SensorWavelengthMetres &&
               cached.PupilResolution == candidate.PupilResolution &&
               cached.KernelRadiusPixels == candidate.KernelRadiusPixels &&
               cached.PixelSubsamples == candidate.PixelSubsamples;
    }
};

CameraApertureGpuSession::CameraApertureGpuSession() noexcept = default;
CameraApertureGpuSession::~CameraApertureGpuSession() noexcept
{
    Reset();
}

void CameraApertureGpuSession::Reset() noexcept
{
    if (mState.Get() != nullptr)
    {
        mState->ClearAll();
    }
}

Status CameraApertureGpuSession::Execute(rhi::DeviceHandle device,
                                         rhi::SurfaceHandle surface,
                                         const CameraApertureShaders& shaders,
                                         const CameraApertureSettings& settings,
                                         BorrowedView<const math::Vector3> inputRgb,
                                         uint32 width,
                                         uint32 height,
                                         CameraApertureValidation& outValidation) noexcept
{
    if (mState.Get() == nullptr)
    {
        mState.Reset(new (std::nothrow) State);
        if (mState.Get() == nullptr)
        {
            SetValidation(outValidation, CameraApertureProblem::OutOfMemory, "Failed to allocate GPU session state.");
            return Status::OutOfMemory;
        }
    }
    State& state = *mState;

    CameraApertureGeometry geometry;
    if (ResolveCameraApertureGeometry(settings, width, height, geometry, outValidation) == false)
    {
        return outValidation.Problem == CameraApertureProblem::UnsupportedBladeCount ? Status::Unsupported
                                                                                     : Status::InvalidDescription;
    }
    usize pixelCount = 0;
    if (foundation::TryMultiply(usize{width}, usize{height}, pixelCount) == false || inputRgb.GetSize() != pixelCount ||
        ArePixelsFinite(inputRgb) == false)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::InvalidInputBuffer,
                      "Input linear RGB buffer must have width * height finite pixels.");
        return Status::InvalidDescription;
    }

    const CameraApertureHistoryKey candidateKey{settings, width, height};
    const bool shouldReset =
        state.HasOutput == false || ShouldResetCameraApertureHistory(state.AcceptedKey, candidateKey);

    if (settings.Mode == CameraApertureMode::Bypass || settings.ApertureDiameterMetres == 0.0)
    {
        Array<math::Vector3> copied;
        if (copied.TryResize(pixelCount) == false)
        {
            SetValidation(outValidation, CameraApertureProblem::OutOfMemory, "Host allocation failed for bypass copy.");
            return Status::OutOfMemory;
        }
        if (pixelCount > 0 && inputRgb.GetDataOrNull() != nullptr)
        {
            std::memcpy(copied.GetData(), inputRgb.GetDataOrNull(), pixelCount * sizeof(math::Vector3));
        }
        const float64 pixelArea = geometry.PixelAreaSquareMetres > 0.0 ? geometry.PixelAreaSquareMetres : 1.0;
        float64 energy = 0.0;
        for (usize index = 0; index < pixelCount; ++index)
        {
            energy += ComputeRgbLuminance(copied[index]) * pixelArea;
        }
        CameraApertureMetrics metrics;
        metrics.InputEnergy = energy;
        metrics.OutputFrameEnergy = energy;
        metrics.KernelRetainedEnergy = 1.0;
        metrics.HostOutputBytes = static_cast<uint64>(pixelCount) * sizeof(math::Vector3);
        metrics.RealizationCount = 1;
        metrics.OutputIdentity = ComputeCameraApertureOutputIdentity({copied.GetData(), copied.GetSize()});

        state.ClearPsfCache();
        state.Output = foundation::Move(copied);
        state.Variance.Clear();
        state.AcceptedKey = candidateKey;
        state.Geometry = geometry;
        state.Metrics = metrics;
        state.HasOutput = true;
        state.DidResetHistory = shouldReset;
        ClearValidation(outValidation);
        return Status::Ready;
    }

    rhi::ComputeCapabilities capabilities;
    if (rhi::GetComputeCapabilities(device, capabilities) != Status::Ready)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::DeviceUnavailable,
                      "GPU compute is unavailable on this device. Use a compute-capable backend or set Mode to "
                      "Bypass.");
        return Status::Unsupported;
    }

    const uint32 kernelSide = settings.KernelRadiusPixels * 2 + 1;
    usize kernelCount = 0;
    usize psfBytes = 0;
    usize imageVectorBytes = 0;
    usize psfParameterBytes = LUDUS_CAMERA_APERTURE_PSF_PARAM_RECORDS * sizeof(math::Vector4);
    if (foundation::TryMultiply(usize{kernelSide}, usize{kernelSide}, kernelCount) == false ||
        foundation::TryMultiply(kernelCount, sizeof(math::Vector4), psfBytes) == false ||
        foundation::TryMultiply(pixelCount, sizeof(math::Vector4), imageVectorBytes) == false)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::ScratchBudgetExceeded,
                      "GPU buffer size overflowed. Reduce capture resolution or KernelRadiusPixels.");
        return Status::CapacityExceeded;
    }
    const usize runParameterBytes =
        settings.Mode == CameraApertureMode::IntensityMean
            ? LUDUS_CAMERA_APERTURE_CONVOLVE_PARAM_RECORDS * sizeof(uint32) * VECTOR_WORD_COUNT
            : LUDUS_CAMERA_APERTURE_ENSEMBLE_PARAM_RECORDS * sizeof(uint32) * VECTOR_WORD_COUNT;
    const usize estimatedDeviceBytes =
        psfBytes + psfParameterBytes + imageVectorBytes * RUN_IMAGE_BUFFER_COUNT + runParameterBytes;
    if (estimatedDeviceBytes > settings.ScratchByteBudget)
    {
        SetValidation(outValidation,
                      CameraApertureProblem::ScratchBudgetExceeded,
                      "Required GPU buffer bytes exceed ScratchByteBudget. Reduce resolution/KernelRadiusPixels or "
                      "raise the budget.");
        return Status::CapacityExceeded;
    }

    uint64 psfBuildNanoseconds = 0;
    uint64 readbackNanoseconds = 0;
    uint64 executeNanoseconds = 0;
    bool didRebuildPsf = false;
    rhi::ComputeWorkload candidatePsfWorkload;
    Array<math::Vector4> candidatePsfHost;

    const bool shouldReusePsf = state.IsPsfCacheReusable(device, candidateKey);
    rhi::BufferHandle psfBuffer;
    if (shouldReusePsf == true)
    {
        if (state.PsfWorkload.GetBuffer(1, psfBuffer) != Status::Ready)
        {
            SetValidation(outValidation,
                          CameraApertureProblem::GpuFailure,
                          "Cached PSF buffer handle became unavailable. Reset the session and retry.");
            return Status::Failed;
        }
    }
    else
    {
        didRebuildPsf = true;
        const uint64 psfStart = time::NowTicks();
        StaticArray<math::Vector4, LUDUS_CAMERA_APERTURE_PSF_PARAM_RECORDS> psfParameters{};
        const float32 invWavelengthFocal =
            static_cast<float32>(1.0 / (settings.SensorWavelengthMetres * settings.FocalLengthMetres));
        const float32 pupilStep =
            static_cast<float32>(settings.ApertureDiameterMetres / static_cast<float64>(settings.PupilResolution));
        psfParameters[0] = {static_cast<float32>(geometry.ApertureRadiusMetres),
                            static_cast<float32>(settings.BladeRotationRadians),
                            invWavelengthFocal,
                            pupilStep};
        psfParameters[1] = {static_cast<float32>(geometry.PixelPitchXMetres),
                            static_cast<float32>(geometry.PixelPitchYMetres),
                            static_cast<float32>(geometry.ParsevalEnergyScale),
                            static_cast<float32>(1.0 / math::Sqrt(geometry.ParsevalEnergyScale))};
        const StaticArray<uint32, VECTOR_WORD_COUNT> counts{
            {settings.PupilResolution, settings.KernelRadiusPixels, settings.PixelSubsamples, settings.BladeCount}};
        const StaticArray<uint32, VECTOR_WORD_COUNT> kernelInfo{{kernelSide, static_cast<uint32>(kernelCount), 0, 0}};
        std::memcpy(&psfParameters[2], counts.GetData(), sizeof(counts));
        std::memcpy(&psfParameters[VECTOR_WORD_COUNT - 1], kernelInfo.GetData(), sizeof(kernelInfo));

        const StaticArray<rhi::ComputeWorkloadBuffer, PSF_BUFFER_COUNT> psfBuffers{{
            {psfParameterBytes,
             AsConstBytes(BorrowedView<const math::Vector4>{psfParameters.GetData(), psfParameters.GetSize()}),
             true},
            {psfBytes, {}, false},
        }};
        const StaticArray<rhi::ComputeWorkloadBinding, PSF_BUFFER_COUNT> psfBindings{{
            {psf_slots::PARAMETERS, 0, 0, psfParameterBytes, false},
            {psf_slots::PSF_OUT, 1, 0, psfBytes, true},
        }};
        rhi::ComputeWorkloadKernel psfKernel;
        psfKernel.NameOrNull = "Camera aperture PSF";
        psfKernel.Shader = shaders.Psf;
        psfKernel.Bindings = {psfBindings.GetData(), psfBindings.GetSize()};
        psfKernel.GroupsX = ComputeGroupCount(kernelSide, LUDUS_CAMERA_APERTURE_KERNEL_GROUP_SIZE);
        psfKernel.GroupsY = ComputeGroupCount(kernelSide, LUDUS_CAMERA_APERTURE_KERNEL_GROUP_SIZE);
        Status status = candidatePsfWorkload.Initialize(device,
                                                        {{psfBuffers.GetData(), psfBuffers.GetSize()},
                                                         {&psfKernel, 1},
                                                         static_cast<usize>(settings.ScratchByteBudget)});
        if (IsAcceptedStatus(status) == false)
        {
            SetValidation(outValidation,
                          CameraApertureProblem::GpuFailure,
                          "Failed to initialize GPU PSF compute workload. Check shader artifacts and memory budget.");
            return status;
        }
        if (status == Status::Pending)
        {
            status = WaitForWorkload(device, candidatePsfWorkload);
        }
        if (status != Status::Ready)
        {
            SetValidation(outValidation, CameraApertureProblem::GpuFailure, "GPU PSF shader preparation failed.");
            return status;
        }
        if (candidatePsfHost.TryResize(kernelCount) == false)
        {
            SetValidation(outValidation, CameraApertureProblem::OutOfMemory, "Failed to allocate host PSF readback.");
            return Status::OutOfMemory;
        }
        ExecutionTimings psfTimings{};
        status = ExecuteAndReadBuffer(device,
                                      surface,
                                      candidatePsfWorkload,
                                      1,
                                      reinterpret_cast<uint8*>(candidatePsfHost.GetData()),
                                      psfBytes,
                                      psfTimings);
        readbackNanoseconds += psfTimings.ReadbackNanoseconds;
        psfBuildNanoseconds = time::NowTicks() - psfStart;
        if (status != Status::Ready)
        {
            SetValidation(outValidation, CameraApertureProblem::GpuFailure, "GPU PSF dispatch or readback failed.");
            return status;
        }
        for (usize index = 0; index < candidatePsfHost.GetSize(); ++index)
        {
            if (static_cast<float64>(candidatePsfHost[index].Z) > 1.0 + MAX_UNIT_TAP_TOLERANCE)
            {
                SetValidation(outValidation,
                              CameraApertureProblem::InvalidSampling,
                              "Normalized GPU PSF tap weight exceeded 1.0 due to sensor undersampling. Increase "
                              "PixelSubsamples or capture resolution.");
                return Status::InvalidDescription;
            }
        }
        if (candidatePsfWorkload.GetBuffer(1, psfBuffer) != Status::Ready)
        {
            SetValidation(outValidation, CameraApertureProblem::GpuFailure, "Failed to borrow built GPU PSF buffer.");
            return Status::Failed;
        }
    }

    Array<math::Vector4> uploadInput;
    if (uploadInput.TryResize(pixelCount) == false)
    {
        SetValidation(outValidation, CameraApertureProblem::OutOfMemory, "Host allocation failed for GPU input.");
        return Status::OutOfMemory;
    }
    for (usize index = 0; index < pixelCount; ++index)
    {
        const math::Vector3& pixel = inputRgb[index];
        uploadInput[index] = {pixel.X, pixel.Y, pixel.Z, 1.0F};
    }

    Array<math::Vector4> primaryOut;
    Array<math::Vector4> secondaryOut;
    if (primaryOut.TryResize(pixelCount) == false || secondaryOut.TryResize(pixelCount) == false)
    {
        SetValidation(outValidation, CameraApertureProblem::OutOfMemory, "Host allocation failed for GPU readback.");
        return Status::OutOfMemory;
    }

    rhi::ComputeWorkload runWorkload;
    uint32 activeRealizations = 1;
    if (settings.Mode == CameraApertureMode::IntensityMean)
    {
        const StaticArray<uint32, VECTOR_WORD_COUNT> parameters{
            {width, height, settings.KernelRadiusPixels, kernelSide}};
        const StaticArray<rhi::ComputeWorkloadBuffer, RUN_BUFFER_COUNT> buffers{{
            {sizeof(parameters),
             AsConstBytes(BorrowedView<const uint32>{parameters.GetData(), parameters.GetSize()}),
             true},
            {imageVectorBytes,
             AsConstBytes(BorrowedView<const math::Vector4>{uploadInput.GetData(), uploadInput.GetSize()}),
             true},
            {psfBytes, {}, true, psfBuffer},
            {imageVectorBytes, {}, false},
            {imageVectorBytes, {}, false},
        }};
        const StaticArray<rhi::ComputeWorkloadBinding, RUN_BUFFER_COUNT> bindings{{
            {convolve_slots::PARAMETERS, 0, 0, sizeof(parameters), false},
            {convolve_slots::INPUT_COLORS, 1, 0, imageVectorBytes, false},
            {convolve_slots::PSF, 2, 0, psfBytes, false},
            {convolve_slots::OUTPUT_COLORS, PRIMARY_OUTPUT_BUFFER_INDEX, 0, imageVectorBytes, true},
            {convolve_slots::EDGE_LOSS_OUT, SECONDARY_OUTPUT_BUFFER_INDEX, 0, imageVectorBytes, true},
        }};
        rhi::ComputeWorkloadKernel kernel;
        kernel.NameOrNull = "Camera aperture convolve";
        kernel.Shader = shaders.Convolve;
        kernel.Bindings = {bindings.GetData(), bindings.GetSize()};
        kernel.GroupsX = ComputeGroupCount(width, LUDUS_CAMERA_APERTURE_GROUP_SIZE);
        kernel.GroupsY = ComputeGroupCount(height, LUDUS_CAMERA_APERTURE_GROUP_SIZE);
        Status status = runWorkload.Initialize(
            device,
            {{buffers.GetData(), buffers.GetSize()}, {&kernel, 1}, static_cast<usize>(settings.ScratchByteBudget)});
        if (IsAcceptedStatus(status) == false)
        {
            SetValidation(outValidation,
                          CameraApertureProblem::GpuFailure,
                          "Failed to initialize GPU aperture convolution workload.");
            return status;
        }
        if (status == Status::Pending)
        {
            status = WaitForWorkload(device, runWorkload);
        }
        if (status != Status::Ready)
        {
            SetValidation(outValidation, CameraApertureProblem::GpuFailure, "GPU aperture convolution setup failed.");
            return status;
        }
        ExecutionTimings convolveTimings{};
        status = ExecuteAndReadBuffer(device,
                                      surface,
                                      runWorkload,
                                      PRIMARY_OUTPUT_BUFFER_INDEX,
                                      reinterpret_cast<uint8*>(primaryOut.GetData()),
                                      imageVectorBytes,
                                      convolveTimings);
        executeNanoseconds = convolveTimings.ExecuteNanoseconds;
        uint64 convolveReadbackNs = convolveTimings.ReadbackNanoseconds;
        if (status == Status::Ready)
        {
            status = ReadSecondBuffer(device,
                                      runWorkload,
                                      SECONDARY_OUTPUT_BUFFER_INDEX,
                                      reinterpret_cast<uint8*>(secondaryOut.GetData()),
                                      imageVectorBytes,
                                      convolveReadbackNs);
        }
        readbackNanoseconds += convolveReadbackNs;
        if (status != Status::Ready)
        {
            SetValidation(outValidation,
                          CameraApertureProblem::GpuFailure,
                          "GPU aperture convolution dispatch or readback failed.");
            return status;
        }
    }
    else
    {
        activeRealizations = settings.Mode == CameraApertureMode::EqualPhaseControl ? 1u : settings.RealizationCount;
        math::RandomKey randomKey{};
        if (settings.Mode == CameraApertureMode::RandomizedPhaseEnsemble &&
            math::TryMakeRandomKey(settings.Seed, LUDUS_CAMERA_APERTURE_RANDOM_DOMAIN, randomKey) !=
                math::MathStatus::Success)
        {
            SetValidation(outValidation,
                          CameraApertureProblem::InvalidSampling,
                          "Failed to derive Philox4x32-10 random key from Seed.");
            return Status::InvalidDescription;
        }
        const uint32 keyLow = static_cast<uint32>(randomKey.Value & KEY_LOW_MASK);
        const uint32 keyHigh = static_cast<uint32>(randomKey.Value >> KEY_HIGH_SHIFT);
        const StaticArray<uint32, ENSEMBLE_PARAMETER_WORD_COUNT> parameters{{width,
                                                                             height,
                                                                             settings.KernelRadiusPixels,
                                                                             kernelSide,
                                                                             activeRealizations,
                                                                             static_cast<uint32>(settings.Mode),
                                                                             keyLow,
                                                                             keyHigh}};
        const StaticArray<rhi::ComputeWorkloadBuffer, RUN_BUFFER_COUNT> buffers{{
            {sizeof(parameters),
             AsConstBytes(BorrowedView<const uint32>{parameters.GetData(), parameters.GetSize()}),
             true},
            {imageVectorBytes,
             AsConstBytes(BorrowedView<const math::Vector4>{uploadInput.GetData(), uploadInput.GetSize()}),
             true},
            {psfBytes, {}, true, psfBuffer},
            {imageVectorBytes, {}, false},
            {imageVectorBytes, {}, false},
        }};
        const StaticArray<rhi::ComputeWorkloadBinding, RUN_BUFFER_COUNT> bindings{{
            {ensemble_slots::PARAMETERS, 0, 0, sizeof(parameters), false},
            {ensemble_slots::INPUT_COLORS, 1, 0, imageVectorBytes, false},
            {ensemble_slots::PSF, 2, 0, psfBytes, false},
            {ensemble_slots::MEAN_OUT, PRIMARY_OUTPUT_BUFFER_INDEX, 0, imageVectorBytes, true},
            {ensemble_slots::VARIANCE_OUT, SECONDARY_OUTPUT_BUFFER_INDEX, 0, imageVectorBytes, true},
        }};
        rhi::ComputeWorkloadKernel kernel;
        kernel.NameOrNull = "Camera aperture ensemble";
        kernel.Shader = shaders.Ensemble;
        kernel.Bindings = {bindings.GetData(), bindings.GetSize()};
        kernel.GroupsX = ComputeGroupCount(width, LUDUS_CAMERA_APERTURE_GROUP_SIZE);
        kernel.GroupsY = ComputeGroupCount(height, LUDUS_CAMERA_APERTURE_GROUP_SIZE);
        Status status = runWorkload.Initialize(
            device,
            {{buffers.GetData(), buffers.GetSize()}, {&kernel, 1}, static_cast<usize>(settings.ScratchByteBudget)});
        if (IsAcceptedStatus(status) == false)
        {
            SetValidation(outValidation,
                          CameraApertureProblem::GpuFailure,
                          "Failed to initialize GPU aperture ensemble workload.");
            return status;
        }
        if (status == Status::Pending)
        {
            status = WaitForWorkload(device, runWorkload);
        }
        if (status != Status::Ready)
        {
            SetValidation(outValidation, CameraApertureProblem::GpuFailure, "GPU aperture ensemble setup failed.");
            return status;
        }
        ExecutionTimings ensembleTimings{};
        status = ExecuteAndReadBuffer(device,
                                      surface,
                                      runWorkload,
                                      PRIMARY_OUTPUT_BUFFER_INDEX,
                                      reinterpret_cast<uint8*>(primaryOut.GetData()),
                                      imageVectorBytes,
                                      ensembleTimings);
        executeNanoseconds = ensembleTimings.ExecuteNanoseconds;
        uint64 ensembleReadbackNs = ensembleTimings.ReadbackNanoseconds;
        if (status == Status::Ready)
        {
            status = ReadSecondBuffer(device,
                                      runWorkload,
                                      SECONDARY_OUTPUT_BUFFER_INDEX,
                                      reinterpret_cast<uint8*>(secondaryOut.GetData()),
                                      imageVectorBytes,
                                      ensembleReadbackNs);
        }
        readbackNanoseconds += ensembleReadbackNs;
        if (status != Status::Ready)
        {
            SetValidation(outValidation,
                          CameraApertureProblem::GpuFailure,
                          "GPU aperture ensemble dispatch or readback failed.");
            return status;
        }
    }

    Array<math::Vector3> outputRgb;
    Array<math::Vector3> varianceRgb;
    if (outputRgb.TryResize(pixelCount) == false ||
        (settings.Mode != CameraApertureMode::IntensityMean && varianceRgb.TryResize(pixelCount) == false))
    {
        SetValidation(outValidation, CameraApertureProblem::OutOfMemory, "Host allocation failed for final output.");
        return Status::OutOfMemory;
    }
    const float64 pixelArea = geometry.PixelAreaSquareMetres > 0.0 ? geometry.PixelAreaSquareMetres : 1.0;
    float64 inputEnergy = 0.0;
    float64 outputFrameEnergy = 0.0;
    float64 frameEdgeLossEnergy = 0.0;
    for (usize index = 0; index < pixelCount; ++index)
    {
        const math::Vector3 filtered{primaryOut[index].X, primaryOut[index].Y, primaryOut[index].Z};
        outputRgb[index] = filtered;
        inputEnergy += ComputeRgbLuminance(inputRgb[index]) * pixelArea;
        outputFrameEnergy += ComputeRgbLuminance(filtered) * pixelArea;
        if (settings.Mode == CameraApertureMode::IntensityMean)
        {
            const math::Vector3 lost{secondaryOut[index].X, secondaryOut[index].Y, secondaryOut[index].Z};
            frameEdgeLossEnergy += ComputeRgbLuminance(lost) * pixelArea;
        }
        else
        {
            varianceRgb[index] = {secondaryOut[index].X, secondaryOut[index].Y, secondaryOut[index].Z};
        }
    }

    if (didRebuildPsf == true)
    {
        state.PsfWorkload = foundation::Move(candidatePsfWorkload);
        state.PsfHost = foundation::Move(candidatePsfHost);
        state.PsfDevice = device;
        state.CachedPsfKey = candidateKey;
        state.HasCachedPsf = true;
    }

    float64 retainedEnergy = 0.0;
    for (usize index = 0; index < state.PsfHost.GetSize(); ++index)
    {
        retainedEnergy += static_cast<float64>(state.PsfHost[index].Z);
    }

    CameraApertureMetrics metrics;
    metrics.InputEnergy = inputEnergy;
    metrics.OutputFrameEnergy = outputFrameEnergy;
    metrics.FrameEdgeLossEnergy = frameEdgeLossEnergy;
    metrics.FrameEdgeLossFraction = inputEnergy > 0.0 ? frameEdgeLossEnergy / inputEnergy : 0.0;
    metrics.KernelRetainedEnergy = retainedEnergy;
    metrics.KernelTruncatedEnergy = math::Max(0.0, 1.0 - retainedEnergy);
    metrics.PsfBuildNanoseconds = psfBuildNanoseconds;
    metrics.ExecuteNanoseconds = executeNanoseconds;
    metrics.ReadbackNanoseconds = readbackNanoseconds;
    metrics.PeakScratchBytes = static_cast<uint64>(estimatedDeviceBytes);
    metrics.DeviceBufferBytes = static_cast<uint64>(estimatedDeviceBytes);
    metrics.HostOutputBytes = static_cast<uint64>(outputRgb.GetSize() + varianceRgb.GetSize()) * sizeof(math::Vector3);
    metrics.Seed = settings.Seed;
    metrics.RealizationCount = activeRealizations;
    metrics.OutputIdentity = ComputeCameraApertureOutputIdentity({outputRgb.GetData(), outputRgb.GetSize()});

    state.Output = foundation::Move(outputRgb);
    state.Variance = foundation::Move(varianceRgb);
    state.AcceptedKey = candidateKey;
    state.Geometry = geometry;
    state.Metrics = metrics;
    state.HasOutput = true;
    state.DidResetHistory = shouldReset;
    ClearValidation(outValidation);
    return Status::Ready;
}

bool CameraApertureGpuSession::HasAcceptedOutput() const noexcept
{
    return mState.Get() != nullptr && mState->HasOutput == true;
}

bool CameraApertureGpuSession::DidResetHistoryOnLastExecute() const noexcept
{
    return mState.Get() != nullptr && mState->DidResetHistory == true;
}

BorrowedView<const math::Vector3> CameraApertureGpuSession::GetOutput() const noexcept
{
    if (mState.Get() == nullptr || mState->HasOutput == false)
    {
        return {};
    }
    return {mState->Output.GetData(), mState->Output.GetSize()};
}

BorrowedView<const math::Vector3> CameraApertureGpuSession::GetVariance() const noexcept
{
    if (mState.Get() == nullptr || mState->HasOutput == false)
    {
        return {};
    }
    return {mState->Variance.GetData(), mState->Variance.GetSize()};
}

BorrowedView<const math::Vector4> CameraApertureGpuSession::GetPsf() const noexcept
{
    if (mState.Get() == nullptr || mState->HasCachedPsf == false)
    {
        return {};
    }
    return {mState->PsfHost.GetData(), mState->PsfHost.GetSize()};
}

const CameraApertureGeometry& CameraApertureGpuSession::GetGeometry() const noexcept
{
    static const CameraApertureGeometry EMPTY_GEOMETRY{};
    return mState.Get() != nullptr ? mState->Geometry : EMPTY_GEOMETRY;
}

const CameraApertureMetrics& CameraApertureGpuSession::GetMetrics() const noexcept
{
    static const CameraApertureMetrics EMPTY_METRICS{};
    return mState.Get() != nullptr ? mState->Metrics : EMPTY_METRICS;
}

const CameraApertureHistoryKey& CameraApertureGpuSession::GetAcceptedHistoryKey() const noexcept
{
    static const CameraApertureHistoryKey EMPTY_KEY{};
    return mState.Get() != nullptr ? mState->AcceptedKey : EMPTY_KEY;
}
} // namespace ludus::graphics::renderer
