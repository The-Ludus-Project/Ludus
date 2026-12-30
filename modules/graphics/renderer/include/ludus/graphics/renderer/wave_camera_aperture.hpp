#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/raster.h>

#include <ludus/graphics/renderer/wave_camera_aperture_layout.h>

// Thanks to Yuxiang Sun, Gladimir V. G. Baranoski, Frank Fan and Scott Steinfield,
// "A Phasor-based Camera-Space Construction for Making Radiometric Accumulation Assumptions Explicit",
// EGSR 2026, https://doi.org/10.2312/sr.20261012, sections 3.4, 4.3, Eqs. 8-9, and Fig. 10.
// Design #3802 and implementation #3803: docs/architecture/rendering-algorithms.md.

/// @file
/// In-focus camera aperture diffraction for the Wave Tracing graph: shared physical parameterization,
/// validation with repair guidance, CPU double-precision oracle, independent Airy/polygon checks,
/// and nonblocking RHI GPU compute execution on frozen scene-linear RGB images.
namespace ludus::graphics::renderer
{
/// Version of the in-focus camera aperture diffraction profile contract.
inline constexpr foundation::uint32 CAMERA_APERTURE_PROFILE_VERSION = 1;
/// Default physical sensor wavelength in metres (550 nm), distinct from any scaled scene wavelength.
inline constexpr foundation::float64 DEFAULT_CAMERA_APERTURE_WAVELENGTH_METRES = 550.0e-9;
/// Smallest admitted physical sensor wavelength in metres (100 nm).
inline constexpr foundation::float64 MIN_CAMERA_APERTURE_WAVELENGTH_METRES = 100.0e-9;
/// Largest admitted physical sensor wavelength in metres (10 um).
inline constexpr foundation::float64 MAX_CAMERA_APERTURE_WAVELENGTH_METRES = 10.0e-6;
/// Conversion factor from millimetres (CameraOptics fields) to metres.
inline constexpr foundation::float64 CAMERA_MILLIMETRES_TO_METRES = 1.0e-3;
/// First zero of J_1(u), dimensionless.
inline constexpr foundation::float64 AIRY_FIRST_DARK_RING_U = 3.8317059702075123;
/// Airy first-minimum radius coefficient (j_{1,1} / pi), multiplied by wavelength * fNumber.
inline constexpr foundation::float64 AIRY_FIRST_MINIMUM_FACTOR = 1.2196698912665045;
/// Maximum bytes in a validation diagnostic message.
inline constexpr foundation::usize MAX_CAMERA_APERTURE_MESSAGE_BYTES = 255;
/// Default bounded peak scratch memory budget in bytes (64 MiB).
inline constexpr foundation::uint64 DEFAULT_CAMERA_APERTURE_SCRATCH_BUDGET_BYTES =
    foundation::uint64{64} * foundation::uint64{1024} * foundation::uint64{1024};
/// Maximum pupil quadrature cells per axis (from shared layout header).
inline constexpr foundation::uint32 MAX_CAMERA_APERTURE_PUPIL_RESOLUTION = LUDUS_CAMERA_APERTURE_MAX_PUPIL_RESOLUTION;
/// Maximum PSF kernel radius in pixels (from shared layout header).
inline constexpr foundation::uint32 MAX_CAMERA_APERTURE_KERNEL_RADIUS = LUDUS_CAMERA_APERTURE_MAX_KERNEL_RADIUS;
/// Maximum sub-pixel quadrature samples per axis (from shared layout header).
inline constexpr foundation::uint32 MAX_CAMERA_APERTURE_SUBSAMPLES = LUDUS_CAMERA_APERTURE_MAX_SUBSAMPLES;
/// Maximum randomized-phase ensemble realizations (from shared layout header).
inline constexpr foundation::uint32 MAX_CAMERA_APERTURE_REALIZATIONS = LUDUS_CAMERA_APERTURE_MAX_REALIZATIONS;
/// Maximum sensor image width or height in pixels (from shared layout header).
inline constexpr foundation::uint32 MAX_CAMERA_APERTURE_IMAGE_EXTENT = LUDUS_CAMERA_APERTURE_MAX_IMAGE_EXTENT;
/// Default midpoint quadrature cells per axis over the pupil.
inline constexpr foundation::uint32 DEFAULT_CAMERA_APERTURE_PUPIL_RESOLUTION = 64;
/// Default PSF kernel half-width in sensor pixels.
inline constexpr foundation::uint32 DEFAULT_CAMERA_APERTURE_KERNEL_RADIUS = 16;
/// Default independent random-phase realizations for RandomizedPhaseEnsemble.
inline constexpr foundation::uint32 DEFAULT_CAMERA_APERTURE_REALIZATIONS = 256;
/// Blade count identifying the regular hexagonal pupil in this profile.
inline constexpr foundation::uint32 CAMERA_APERTURE_HEXAGON_BLADES = LUDUS_CAMERA_APERTURE_HEXAGON_BLADES;

/// Bounded diagnostic message type for camera aperture validation.
using CameraApertureMessage = foundation::StaticString<MAX_CAMERA_APERTURE_MESSAGE_BYTES>;

/// Operating mode of the camera aperture sensor stage.
enum class CameraApertureMode : foundation::uint8
{
    /// Explicit pinhole bypass: leaves scene-linear images unchanged with zero filter cost.
    Bypass = LUDUS_CAMERA_APERTURE_MODE_BYPASS,
    /// Deterministic zero-padded linear convolution with the Parseval-normalized intensity PSF.
    IntensityMean = LUDUS_CAMERA_APERTURE_MODE_INTENSITY_MEAN,
    /// Seeded randomized-phase coherent propagation averaged over realizations (statistical check on the mean).
    RandomizedPhaseEnsemble = LUDUS_CAMERA_APERTURE_MODE_RANDOM_PHASE_ENSEMBLE,
    /// Negative control assigning equal phase zero to every input cell (coherent field addition).
    EqualPhaseControl = LUDUS_CAMERA_APERTURE_MODE_EQUAL_PHASE_CONTROL,
};

/// Explicit failure/rejection reason reported with a concrete repair message.
enum class CameraApertureProblem : foundation::uint8
{
    None,                  ///< Valid configuration or successful execution.
    NonFiniteInput,        ///< One or more numeric inputs are NaN or infinite.
    InvalidExtent,         ///< Capture extent is zero or exceeds MAX_CAMERA_APERTURE_IMAGE_EXTENT.
    InvalidWavelength,     ///< Physical sensor wavelength is outside admitted bounds.
    InvalidFocalLength,    ///< Focal length is nonpositive.
    InvalidAperture,       ///< Aperture diameter is negative or zero in an active diffraction mode.
    InvalidGate,           ///< Fitted sensor gate width or height is nonpositive.
    UnsupportedBladeCount, ///< Blade count is outside this profile's admitted set (0 circular, 6 hexagon).
    InvalidSampling,       ///< Pupil resolution, kernel radius or sub-pixel sample count is invalid.
    InvalidRealizations,   ///< Realization count is zero or exceeds MAX_CAMERA_APERTURE_REALIZATIONS.
    PhaseUndersampling,    ///< Pupil quadrature cell phase step exceeds pi/2 at the kernel corner.
    ScratchBudgetExceeded, ///< Required host or device scratch exceeds ScratchByteBudget.
    InvalidInputBuffer,    ///< Input pixel view size does not match width * height or contains nonfinite values.
    DeviceUnavailable,     ///< GPU compute device or required shader artifact is unavailable.
    OutOfMemory,           ///< Host allocation failed.
    GpuFailure,            ///< RHI buffer, pipeline, execution or readback failed.
};

/// Validation outcome carrying an explicit problem code and a concrete repair instruction.
struct CameraApertureValidation final
{
    /// Problem code; None when valid.
    CameraApertureProblem Problem = CameraApertureProblem::None;
    /// Actionable message naming the invalid setting and how to repair it.
    CameraApertureMessage Message{};
};

/// Physical inputs for one in-focus camera aperture diffraction pass.
///
/// Populate pupil geometry from GameplayCamera's CameraOptics (converting millimetres to metres)
/// without declaring independent lens parameters. SensorWavelengthMetres is always the physical
/// sensor wavelength in metres, independent of SceneComparisonWavelengthMetres used by Wave Tracing
/// edge diffraction.
///
/// Radiometric measure and pixel footprint: each input pixel holds pre-exposure, pre-ToneMap
/// scene-linear RGB radiance integrated over one pinhole sample. The sensor scales the normalized
/// continuous intensity PSF (units m^-2, uncropped integral == 1) by PixelPitchX * PixelPitchY
/// so each kernel tap is dimensionless energy fraction per pixel; uniform unit radiance therefore
/// remains unit luminance in the interior (minus kernel truncation beyond KernelRadiusPixels),
/// and linear exposure/ToneMap apply exactly once afterwards.
struct CameraApertureSettings final
{
    /// Selected sensor mode; Bypass leaves the Wave Tracing graph unchanged.
    CameraApertureMode Mode = CameraApertureMode::Bypass;
    /// Entrance pupil diameter in metres; zero selects pinhole bypass.
    foundation::float64 ApertureDiameterMetres = 0.0;
    /// Physical focal length in metres.
    foundation::float64 FocalLengthMetres = 0.0;
    /// Fitted sensor gate width in metres (after anamorphic desqueeze).
    foundation::float64 GateWidthMetres = 0.0;
    /// Fitted sensor gate height in metres.
    foundation::float64 GateHeightMetres = 0.0;
    /// Aperture blade count: 0 for circular disk, 6 for inscribed regular hexagon.
    foundation::uint32 BladeCount = 0;
    /// Rotation of the first polygon vertex from camera +X toward +Y, in radians.
    foundation::float64 BladeRotationRadians = 0.0;
    /// True when the camera focus plane is at infinity (recorded in metadata).
    bool IsFocusedAtInfinity = true;
    /// Focus distance along the view axis in metres (recorded in metadata).
    foundation::float64 FocusDistanceMetres = 1.0;
    /// Physical monochromatic sensor wavelength in metres.
    foundation::float64 SensorWavelengthMetres = DEFAULT_CAMERA_APERTURE_WAVELENGTH_METRES;
    /// Optional scaled scene-side comparison wavelength in metres (0 when unscaled). Recorded separately.
    foundation::float64 SceneComparisonWavelengthMetres = 0.0;
    /// Midpoint quadrature cells per axis covering [-R, +R]^2 of the pupil.
    foundation::uint32 PupilResolution = DEFAULT_CAMERA_APERTURE_PUPIL_RESOLUTION;
    /// Half-width of the square discrete PSF kernel in sensor pixels; side = 2 * KernelRadiusPixels + 1.
    foundation::uint32 KernelRadiusPixels = DEFAULT_CAMERA_APERTURE_KERNEL_RADIUS;
    /// Sub-pixel midpoint quadrature samples per axis inside each sensor pixel footprint.
    foundation::uint32 PixelSubsamples = 1;
    /// Number of independent random-phase realizations for RandomizedPhaseEnsemble.
    foundation::uint32 RealizationCount = DEFAULT_CAMERA_APERTURE_REALIZATIONS;
    /// Deterministic root seed for Philox4x32-10 randomized-phase draws.
    foundation::uint64 Seed = 1;
    /// Bounded peak scratch memory budget in bytes for host or GPU buffers.
    foundation::uint64 ScratchByteBudget = DEFAULT_CAMERA_APERTURE_SCRATCH_BUDGET_BYTES;

    /// Exact memberwise comparison for cache and history-reset checks.
    [[nodiscard]] friend constexpr bool operator==(const CameraApertureSettings&,
                                                   const CameraApertureSettings&) = default;
};

/// Derived physical pupil geometry and sensor sampling for a specific capture extent.
struct CameraApertureGeometry final
{
    /// Dimensionless f-number (FocalLengthMetres / ApertureDiameterMetres).
    foundation::float64 FNumber = 0.0;
    /// Pupil radius in metres (ApertureDiameterMetres / 2).
    foundation::float64 ApertureRadiusMetres = 0.0;
    /// Exact pupil area in square metres (disk or inscribed regular polygon).
    foundation::float64 PupilAreaSquareMetres = 0.0;
    /// Physical width of one sensor pixel in metres (GateWidthMetres / Width).
    foundation::float64 PixelPitchXMetres = 0.0;
    /// Physical height of one sensor pixel in metres (GateHeightMetres / Height).
    foundation::float64 PixelPitchYMetres = 0.0;
    /// Physical area of one sensor pixel in square metres.
    foundation::float64 PixelAreaSquareMetres = 0.0;
    /// Theoretical circular Airy first dark ring radius in metres (1.21967 * lambda * N).
    foundation::float64 AiryFirstMinimumMetres = 0.0;
    /// Airy first dark ring radius expressed in horizontal pixels.
    foundation::float64 AiryFirstMinimumPixelsX = 0.0;
    /// Airy first dark ring radius expressed in vertical pixels.
    foundation::float64 AiryFirstMinimumPixelsY = 0.0;
    /// Uncropped Parseval energy scale: PupilArea * (wavelength * focalLength)^2.
    foundation::float64 ParsevalEnergyScale = 0.0;
    /// Maximum phase step in radians across one pupil cell at the kernel corner along X.
    foundation::float64 PupilPhaseStepX = 0.0;
    /// Maximum phase step in radians across one pupil cell at the kernel corner along Y.
    foundation::float64 PupilPhaseStepY = 0.0;
    /// Capture width in pixels.
    foundation::uint32 Width = 0;
    /// Capture height in pixels.
    foundation::uint32 Height = 0;
};

/// Comparable identity of one pupil configuration and sensor extent for cache and history resets.
struct CameraApertureHistoryKey final
{
    /// Settings defining pupil geometry, wavelength, mode and sampling.
    CameraApertureSettings Settings{};
    /// Capture width in pixels.
    foundation::uint32 Width = 0;
    /// Capture height in pixels.
    foundation::uint32 Height = 0;
    /// Exact memberwise comparison.
    [[nodiscard]] friend constexpr bool operator==(const CameraApertureHistoryKey&,
                                                   const CameraApertureHistoryKey&) = default;
};

/// CPU-evaluated Parseval-normalized camera aperture PSF kernel.
struct CameraAperturePsf final
{
    /// Kernel half-width in pixels.
    foundation::uint32 KernelRadius = 0;
    /// Kernel side length in pixels (2 * KernelRadius + 1).
    foundation::uint32 KernelSide = 0;
    /// Derived physical geometry and pixel pitch.
    CameraApertureGeometry Geometry{};
    /// Complex amplitude real component scaled by sqrt(PixelArea / ParsevalEnergyScale), row-major.
    foundation::Array<foundation::float64> AmplitudeReal;
    /// Complex amplitude imaginary component scaled by sqrt(PixelArea / ParsevalEnergyScale), row-major.
    foundation::Array<foundation::float64> AmplitudeImaginary;
    /// Sub-pixel-integrated, Parseval-normalized intensity PSF tap weights, row-major.
    foundation::Array<foundation::float64> Intensity;
    /// Sum of discrete Intensity weights inside the kernel support (<= 1 up to quadrature error).
    foundation::float64 KernelRetainedEnergy = 0.0;
    /// Fraction of uncropped unit energy truncated beyond KernelRadius (1 - KernelRetainedEnergy).
    foundation::float64 KernelTruncatedEnergy = 0.0;
    /// Peak host scratch bytes allocated while building this PSF.
    foundation::uint64 PeakScratchBytes = 0;
};

/// Separate timing, energy conservation, sampling and identity measurements of one execution.
struct CameraApertureMetrics final
{
    /// Sum of input RGB energy weighted by pixel area across the input frame.
    foundation::float64 InputEnergy = 0.0;
    /// Sum of output RGB energy weighted by pixel area retained inside [0, width) x [0, height).
    foundation::float64 OutputFrameEnergy = 0.0;
    /// Exact RGB energy falling outside [0, width) x [0, height) under linear zero-padded convolution.
    foundation::float64 FrameEdgeLossEnergy = 0.0;
    /// FrameEdgeLossEnergy divided by InputEnergy when InputEnergy > 0.
    foundation::float64 FrameEdgeLossFraction = 0.0;
    /// Sum of retained PSF kernel intensity weights.
    foundation::float64 KernelRetainedEnergy = 0.0;
    /// Fraction of uncropped unit PSF energy truncated beyond KernelRadiusPixels.
    foundation::float64 KernelTruncatedEnergy = 0.0;
    /// Wall time spent building or regenerating the PSF, in nanoseconds.
    foundation::uint64 PsfBuildNanoseconds = 0;
    /// Wall time spent executing convolution or ensemble propagation, in nanoseconds.
    foundation::uint64 ExecuteNanoseconds = 0;
    /// Wall time spent reading GPU results back to host memory, in nanoseconds.
    foundation::uint64 ReadbackNanoseconds = 0;
    /// Peak working scratch bytes allocated by this operation.
    foundation::uint64 PeakScratchBytes = 0;
    /// Device storage bytes allocated on the GPU for this job (0 for CPU-only calls).
    foundation::uint64 DeviceBufferBytes = 0;
    /// Host output buffer bytes produced by this job.
    foundation::uint64 HostOutputBytes = 0;
    /// Root seed recorded for ensemble reproducibility.
    foundation::uint64 Seed = 0;
    /// Realization count actually executed (1 for EqualPhaseControl or IntensityMean).
    foundation::uint32 RealizationCount = 1;
    /// FNV-1a 64-bit digest of the raw float32 linear output pixels.
    foundation::uint64 OutputIdentity = 0;
};

/// Compute the exact area of a circular disk (bladeCount < 3) or inscribed regular polygon.
/// @param radiusMetres Positive pupil radius in metres.
/// @param bladeCount Blade count matching SampleUnitAperture's convention.
/// @return Area in square metres, or zero for nonpositive/nonfinite radius.
[[nodiscard]] foundation::float64 ComputeCameraAperturePupilArea(foundation::float64 radiusMetres,
                                                                 foundation::uint32 bladeCount) noexcept;

/// Test whether a pupil-plane point lies inside the circular disk or rotated inscribed regular polygon.
/// @param positionXMetres Horizontal pupil coordinate in metres (+X right).
/// @param positionYMetres Vertical pupil coordinate in metres (+Y up).
/// @param radiusMetres Positive pupil radius in metres.
/// @param bladeCount Fewer than 3 selects the disk; otherwise regular polygon with first vertex on +X.
/// @param bladeRotationRadians Rotation of the first vertex from +X toward +Y, in radians.
[[nodiscard]] bool IsInsideCameraAperturePupil(foundation::float64 positionXMetres,
                                               foundation::float64 positionYMetres,
                                               foundation::float64 radiusMetres,
                                               foundation::uint32 bladeCount,
                                               foundation::float64 bladeRotationRadians) noexcept;

/// Validate settings and derive physical pixel pitch, pupil area, f-number and phase step.
/// @param settings Authored diffraction inputs.
/// @param width Capture width in pixels.
/// @param height Capture height in pixels.
/// @param outGeometry Populated on success; preserved on failure.
/// @param outValidation Populated with Problem == None on success or an actionable repair message on failure.
/// @return True when admitted (including Bypass with valid extent); false otherwise.
[[nodiscard]] bool ResolveCameraApertureGeometry(const CameraApertureSettings& settings,
                                                 foundation::uint32 width,
                                                 foundation::uint32 height,
                                                 CameraApertureGeometry& outGeometry,
                                                 CameraApertureValidation& outValidation) noexcept;

/// Check whether a pupil edit, wavelength edit, sampling change or resize requires resetting history.
/// @return True when the PSF cache and temporal accumulation history must be discarded.
[[nodiscard]] bool ShouldResetCameraApertureHistory(const CameraApertureHistoryKey& previous,
                                                    const CameraApertureHistoryKey& current) noexcept;

/// Evaluate the exact circular Airy disk intensity (2 J_1(u) / u)^2 using spectral quadrature for J_0 and J_1.
/// @param radiusMetres Radial distance from the image point in metres.
/// @param wavelengthMetres Positive monochromatic wavelength in metres.
/// @param fNumber Positive f-number (focalLength / diameter).
/// @param outEncircledEnergyOrNull Optional receiver for exact encircled energy 1 - J_0(u)^2 - J_1(u)^2.
/// @return Normalized peak-one Airy intensity (1 at radius 0).
[[nodiscard]] foundation::float64 EvaluateAiryDiskIntensity(foundation::float64 radiusMetres,
                                                            foundation::float64 wavelengthMetres,
                                                            foundation::float64 fNumber,
                                                            foundation::float64* outEncircledEnergyOrNull) noexcept;

/// Evaluate the exact closed-form Fraunhofer Fourier transform of a rotated inscribed regular polygon
/// using the divergence-theorem edge sum (independent of pupil-grid midpoint quadrature).
/// @param radiusMetres Positive circumradius in metres.
/// @param bladeCount Polygon side count (>= 3).
/// @param bladeRotationRadians Rotation of vertex 0 from +X toward +Y, in radians.
/// @param sensorXMetres Sensor offset X in metres.
/// @param sensorYMetres Sensor offset Y in metres.
/// @param wavelengthMetres Positive wavelength in metres.
/// @param focalLengthMetres Positive focal length in metres.
/// @param outReal Real part of the unnormalized integral over the polygon (units m^2).
/// @param outImaginary Imaginary part of the unnormalized integral over the polygon (units m^2).
/// @return False for invalid/nonfinite inputs; outputs stay preserved on failure.
[[nodiscard]] bool EvaluateRegularPolygonFraunhoferField(foundation::float64 radiusMetres,
                                                         foundation::uint32 bladeCount,
                                                         foundation::float64 bladeRotationRadians,
                                                         foundation::float64 sensorXMetres,
                                                         foundation::float64 sensorYMetres,
                                                         foundation::float64 wavelengthMetres,
                                                         foundation::float64 focalLengthMetres,
                                                         foundation::float64& outReal,
                                                         foundation::float64& outImaginary) noexcept;

/// Build the CPU double-precision Fraunhofer camera aperture PSF kernel with Parseval normalization.
/// @param settings Active non-bypass diffraction settings.
/// @param width Capture width in pixels.
/// @param height Capture height in pixels.
/// @param outPsf Populated kernel on success; preserved on failure.
/// @param outValidation Actionable diagnostic on failure.
/// @return True on success.
[[nodiscard]] bool BuildCameraAperturePsf(const CameraApertureSettings& settings,
                                          foundation::uint32 width,
                                          foundation::uint32 height,
                                          CameraAperturePsf& outPsf,
                                          CameraApertureValidation& outValidation) noexcept;

/// Execute zero-padded linear 2D convolution on the CPU oracle without circular wraparound.
/// @param psf Built normalized PSF kernel from BuildCameraAperturePsf.
/// @param inputRgb Borrowed width * height pre-exposure scene-linear RGB pixels (row-major, never mutated).
/// @param width Image width in pixels.
/// @param height Image height in pixels.
/// @param outOutputRgb Filtered linear RGB output buffer; resized and written on success.
/// @param outMetrics Populated energy, edge-loss, timing, scratch and digest metrics.
/// @param outValidation Actionable diagnostic on failure.
/// @return True on success; caller's inputRgb is never modified.
[[nodiscard]] bool ConvolveCameraApertureLinear(const CameraAperturePsf& psf,
                                                foundation::BorrowedView<const foundation::math::Vector3> inputRgb,
                                                foundation::uint32 width,
                                                foundation::uint32 height,
                                                foundation::Array<foundation::math::Vector3>& outOutputRgb,
                                                CameraApertureMetrics& outMetrics,
                                                CameraApertureValidation& outValidation) noexcept;

/// Evaluate the seeded randomized-phase ensemble (or equal-phase negative control) on the CPU oracle
/// using FoundationMath's Philox4x32-10 draws, matching wave_camera_aperture_ensemble.lusl.
/// @param settings Must select RandomizedPhaseEnsemble or EqualPhaseControl.
/// @param psf Built PSF kernel whose complex amplitude taps propagate the field.
/// @param inputRgb Borrowed width * height frozen linear RGB input (never mutated).
/// @param width Image width in pixels.
/// @param height Image height in pixels.
/// @param outMeanRgb Mean intensity over realizations.
/// @param outVarianceRgb Sample variance across realizations (zero for EqualPhaseControl).
/// @param outMetrics Populated metrics including seed, realization count, timings and digest.
/// @param outValidation Actionable diagnostic on failure.
/// @return True on success.
[[nodiscard]] bool EvaluateCameraApertureEnsembleCpu(const CameraApertureSettings& settings,
                                                     const CameraAperturePsf& psf,
                                                     foundation::BorrowedView<const foundation::math::Vector3> inputRgb,
                                                     foundation::uint32 width,
                                                     foundation::uint32 height,
                                                     foundation::Array<foundation::math::Vector3>& outMeanRgb,
                                                     foundation::Array<foundation::math::Vector3>& outVarianceRgb,
                                                     CameraApertureMetrics& outMetrics,
                                                     CameraApertureValidation& outValidation) noexcept;

/// Compute the 64-bit FNV-1a digest of raw binary32 RGB output pixels for reproducibility records.
[[nodiscard]] foundation::uint64
ComputeCameraApertureOutputIdentity(foundation::BorrowedView<const foundation::math::Vector3> pixels) noexcept;

/// Compiled LUSL compute shader artifacts required by CameraApertureGpuSession.
/// Obtain them with ludus_compile_renderer_shaders for wave_camera_aperture_psf,
/// wave_camera_aperture_convolve and wave_camera_aperture_ensemble.
struct CameraApertureShaders final
{
    /// Compiled wave_camera_aperture_psf compute shader.
    rhi::RasterShaderDescription Psf{};
    /// Compiled wave_camera_aperture_convolve compute shader.
    rhi::RasterShaderDescription Convolve{};
    /// Compiled wave_camera_aperture_ensemble compute shader.
    rhi::RasterShaderDescription Ensemble{};
};

/// Synchronous-submit GPU runner for camera aperture PSF generation, zero-padded linear convolution,
/// and seeded randomized-phase / equal-phase ensemble checks using RHI compute workloads.
///
/// Never falls back to the CPU oracle. When a candidate setting is unsupported or fails, the session
/// reports the problem with a concrete repair message and retains its prior accepted output pixels,
/// geometry and metrics intact. Caches the GPU PSF until CameraApertureHistoryKey changes.
/// Owner thread only, between frames.
class CameraApertureGpuSession final
{
public:
    CameraApertureGpuSession() noexcept;                                           ///< Construct an empty GPU session.
    ~CameraApertureGpuSession() noexcept;                                          ///< Release cached output and state.
    CameraApertureGpuSession(const CameraApertureGpuSession&) = delete;            ///< Ownership is noncopyable.
    CameraApertureGpuSession& operator=(const CameraApertureGpuSession&) = delete; ///< Ownership is nonassignable.

    /// Validate settings, rebuild the GPU PSF only if the history key changed, execute the requested
    /// sensor mode on the GPU, and read back raw linear output pixels and exact energy metrics.
    /// On failure or unsupported setup, preserves the previous accepted output and metrics.
    /// @param device Ready RHI compute device.
    /// @param surface Surface on device used to submit the ordered compute graph.
    /// @param shaders Compiled LUSL compute shader artifacts for the three sensor passes.
    /// @param settings Diffraction settings; Bypass copies inputRgb through with zero GPU filter cost.
    /// @param inputRgb Borrowed width * height pre-exposure scene-linear RGB pixels (never mutated).
    /// @param width Image width in pixels.
    /// @param height Image height in pixels.
    /// @param outValidation Populated with Problem == None on success or an actionable repair message.
    /// @return Ready on success; InvalidDescription, Unsupported, CapacityExceeded, OutOfMemory or RHI error.
    [[nodiscard]] rhi::RasterStatus Execute(rhi::DeviceHandle device,
                                            rhi::SurfaceHandle surface,
                                            const CameraApertureShaders& shaders,
                                            const CameraApertureSettings& settings,
                                            foundation::BorrowedView<const foundation::math::Vector3> inputRgb,
                                            foundation::uint32 width,
                                            foundation::uint32 height,
                                            CameraApertureValidation& outValidation) noexcept;

    /// Release cached PSF buffers, output pixels and history state. Idempotent.
    void Reset() noexcept;

    /// Whether a previous Execute call produced a retained valid output view.
    [[nodiscard]] bool HasAcceptedOutput() const noexcept;
    /// Whether the most recent Execute call invalidated and rebuilt the PSF / reset history.
    [[nodiscard]] bool DidResetHistoryOnLastExecute() const noexcept;
    /// Borrow the latest accepted raw linear RGB output (retained across rejected candidates).
    [[nodiscard]] foundation::BorrowedView<const foundation::math::Vector3> GetOutput() const noexcept;
    /// Borrow the latest accepted per-pixel variance output (populated for ensemble modes).
    [[nodiscard]] foundation::BorrowedView<const foundation::math::Vector3> GetVariance() const noexcept;
    /// Borrow the latest accepted GPU PSF entries as Vector4 (ampReal, ampImag, intensity, 0).
    [[nodiscard]] foundation::BorrowedView<const foundation::math::Vector4> GetPsf() const noexcept;
    /// Derived physical geometry of the latest accepted output.
    [[nodiscard]] const CameraApertureGeometry& GetGeometry() const noexcept;
    /// Timing, energy, scratch, seed and output-identity metrics of the latest accepted output.
    [[nodiscard]] const CameraApertureMetrics& GetMetrics() const noexcept;
    /// History key of the latest accepted PSF cache entry.
    [[nodiscard]] const CameraApertureHistoryKey& GetAcceptedHistoryKey() const noexcept;

private:
    struct State;
    foundation::core::UniquePtr<State> mState;
};
} // namespace ludus::graphics::renderer
