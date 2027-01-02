#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/sequence_content/sequence_content.h>

/// @file
/// A recorded handheld camera move and its conversion to editable sequence camera keys.
///
/// A take holds what a tracked device measured: timestamped device poses, tracking losses and recentering, the
/// device-to-lens transform and the lens policy. It names no World and needs no device to read. Converting one adds
/// an ordinary sequence camera, so playback, editing and packaging never depend on the take. See
/// docs/architecture/phone-performance-capture.md, "Handheld direction". All operations are cold paths that may
/// allocate, without thread affinity.
namespace ludus::content::sequence_content
{
/// Value of a take document's `format` member.
inline constexpr std::string_view CAMERA_TAKE_FORMAT = "ludus.camera-take";
/// Take document version.
inline constexpr uint64 CAMERA_TAKE_VERSION = 1;
/// Largest admitted take document, in bytes.
inline constexpr usize MAX_CAMERA_TAKE_BYTES = usize{16} * 1024 * 1024;
/// Most samples in a take: ten minutes at 60 poses per second.
inline constexpr usize MAX_CAMERA_TAKE_SAMPLES = 36000;
/// Most coordinate frames in a take, one for each calibration or recentering.
inline constexpr usize MAX_CAMERA_TAKE_CALIBRATIONS = 64;
/// Most reference marks in a take.
inline constexpr usize MAX_CAMERA_TAKE_MARKS = 256;
/// Longest take, in microseconds.
inline constexpr uint64 MAX_CAMERA_TAKE_DURATION_US = 3'600'000'000;
/// Longest bridged interval of a take that names none, in microseconds.
inline constexpr uint64 DEFAULT_CAMERA_TAKE_GAP_US = 100'000;
/// Longest interval that a take may ask to bridge by interpolation, in microseconds.
inline constexpr uint64 MAX_CAMERA_TAKE_GAP_US = 1'000'000;
/// Longest stabilization half window, in microseconds.
inline constexpr uint64 MAX_CAMERA_TAKE_SMOOTHING_US = 2'000'000;

/// Which lens the converted camera uses.
enum class CameraTakeLens : uint8
{
    Sequence, ///< Keep the lens of the camera the take is imported as. The device contributes motion only.
    Device,   ///< Use the device's measured vertical field of view for the whole take.
};

/// One measurement, or the report that tracking was lost.
struct CameraTakeSample final
{
    uint64 CaptureUs = 0; ///< Strictly increasing capture time in microseconds on the recorder's clock.
    uint64 Origin = 0;    ///< Calibration this pose belongs to, or zero while tracking is lost.
    /// Right-handed, +Y up, forward -Z, metres. Maps device axes to tracking axes. Ignored while tracking is lost.
    gameplay::camera::CameraPose DeviceToTracking{};
};

/// One coordinate frame. Poses of different frames are never compared or blended.
struct CameraTakeCalibration final
{
    uint64 Origin = 0;                           ///< Nonzero, strictly increasing identity within the take.
    gameplay::camera::CameraPose LensToDevice{}; ///< Lens pose in device axes, in metres.
};

/// An independently measured lens pose, such as a floor mark, for checking the take.
struct CameraTakeMark final
{
    SequenceLabel Label{};                      ///< Display name; may be empty.
    uint64 CaptureUs = 0;                       ///< Time at which the lens was at the mark.
    gameplay::camera::CameraPose LensToStart{}; ///< Known lens pose in the first lens frame, in metres.
    bool HasRotation = false;                   ///< Whether the orientation was measured as well.
};

/// The owned content of one recorded take.
struct CameraTake final
{
    SequenceLabel Device{};                           ///< Recording device model.
    SequenceLabel Method{};                           ///< Tracking method, such as `ARKit world tracking`.
    bool IsSynthetic = false;                         ///< Whether the poses were generated instead of measured.
    uint64 MaximumGapUs = DEFAULT_CAMERA_TAKE_GAP_US; ///< Longest interval between poses that interpolation may bridge.
    uint64 TimingUncertaintyUs = 0;                   ///< Largest known error of a capture time.
    CameraTakeLens Lens = CameraTakeLens::Sequence;   ///< Lens policy.
    float32 VerticalFov = 0;                          ///< Measured vertical field of view in radians for Device.
    /// World pose of the lens at the first tracked sample, when the recorder previewed one.
    gameplay::camera::CameraPose StartToWorld{};
    bool HasStart = false;                                 ///< Whether StartToWorld was recorded.
    foundation::math::Vector3d SubjectStart{};             ///< Framed point in the first lens frame, in metres.
    bool HasSubject = false;                               ///< Whether SubjectStart was measured.
    foundation::Array<CameraTakeCalibration> Calibrations; ///< Coordinate frames in order of use.
    foundation::Array<CameraTakeSample> Samples;           ///< Measurements in time order.
    foundation::Array<CameraTakeMark> Marks;               ///< Reference marks in time order.
};

/// Check times, poses, calibrations, marks and the lens policy.
/// @param take Take to check.
/// @param outError Replaced on every call; its Reason states the repair.
/// @return Success, Malformed or Limit.
[[nodiscard]] SequenceContentStatus TryValidateCameraTake(const CameraTake& take,
                                                          SequenceContentError& outError) noexcept;

/// Read and validate a take document. Unknown, missing and mistyped members are errors.
/// @param json Complete UTF-8 document, at most MAX_CAMERA_TAKE_BYTES.
/// @param outTake Replaced only on Success.
/// @param outError Replaced on every call.
/// @return Success, Malformed, UnsupportedVersion, Limit or OutOfMemory.
[[nodiscard]] SequenceContentStatus
TryReadCameraTake(std::string_view json, CameraTake& outTake, SequenceContentError& outError) noexcept;

/// Validate a take and write its canonical document. Reading the output reproduces the take.
/// @param take Take to write.
/// @param outBytes Replaced only on Success.
/// @param outError Replaced on every call.
/// @return Success, Malformed, Limit or OutOfMemory.
[[nodiscard]] SequenceContentStatus
TryWriteCameraTake(const CameraTake& take, Bytes& outBytes, SequenceContentError& outError) noexcept;

/// How to place a take in a sequence.
struct CameraTakeImport final
{
    /// Camera to add. Camera.Pose is the World pose of the lens at the first tracked sample, and its lens must be
    /// perspective. BindingId is ignored: the camera gets a new identity.
    SequenceBindingRecord Camera{};
    uint64 StartTick = 0;                  ///< Tick of the first tracked sample, inside the playback range.
    foundation::float64 TrackingScale = 1; ///< True metres for each tracked metre, from a measured distance.
    foundation::float64 UnitsPerMetre = 1; ///< World units of camera travel for each true metre of device travel.
    uint64 SmoothingUs = 0;                ///< Stabilization half window in microseconds; zero keeps the raw path.
    foundation::float64 PositionError = 0; ///< Positive bound between keys and the chosen path, in World units.
    foundation::float64 RotationError = 0; ///< Positive bound between keys and the chosen path, in radians.
    usize MaxKeys = 0;                     ///< Hard budget for position and rotation keys together.
    MessageText Generation{};              ///< Recipe noted on both tracks.
};

/// Why a converted camera holds and then cuts.
enum class CameraTakeBreak : uint8
{
    TrackingLost, ///< The device reported a loss. The same coordinate frame resumed, so the camera cuts to it.
    Interval,     ///< Poses stopped for longer than MaximumGapUs without a report. The camera cuts.
    Recentered,   ///< A new coordinate frame began. Motion continues from the held shot; the true offset is unknown.
};

/// One interval without usable tracking. The camera holds its last pose until LastTick.
struct CameraTakeGap final
{
    CameraTakeBreak Kind = CameraTakeBreak::TrackingLost; ///< Cause.
    uint64 FirstTick = 0;                                 ///< Last tracked key before the gap.
    uint64 LastTick = 0;                                  ///< First tracked key after the gap, where the cut is.
};

/// Difference between a path and a mark.
struct CameraTakeError final
{
    foundation::float64 Position = 0; ///< Distance in true metres.
    foundation::float64 Rotation = 0; ///< Angle in radians, when the mark has a rotation.
    foundation::float64 Framing = 0;  ///< Subject displacement as a fraction of frame height, when HasFraming.
};

/// Measured accuracy at one mark.
struct CameraTakeMarkReport final
{
    bool IsTracked = false;       ///< False when the mark falls in a gap; the errors are then meaningless.
    bool HasFraming = false;      ///< Whether the subject and the mark's rotation allow a framing comparison.
    CameraTakeError Raw{};        ///< Recorded path.
    CameraTakeError Stabilized{}; ///< Path after the requested stabilization.
};

/// What a conversion produced.
struct CameraTakeReport final
{
    uint64 BindingId = 0;                   ///< Identity of the added camera.
    uint64 FirstTick = 0;                   ///< First key.
    uint64 LastTick = 0;                    ///< Last key.
    usize TrackedCount = 0;                 ///< Poses used.
    usize PositionKeyCount = 0;             ///< Position keys needed, also set when the budget is exceeded.
    usize RotationKeyCount = 0;             ///< Rotation keys needed, also set when the budget is exceeded.
    uint64 LongestIntervalUs = 0;           ///< Longest bridged interval between poses.
    foundation::float64 TimingError = 0;    ///< Largest rounding of a capture time to a tick, in seconds.
    foundation::float64 PositionError = 0;  ///< Largest difference between the sampled keys and the chosen path.
    foundation::float64 RotationError = 0;  ///< As PositionError, in radians.
    foundation::float64 PositionChange = 0; ///< Largest displacement by stabilization, in World units.
    foundation::float64 RotationChange = 0; ///< Largest turn by stabilization, in radians.
    /// TrackingScale that best fits the marks of the first coordinate frame, or zero without enough travel.
    foundation::float64 FittedScale = 0;
    foundation::Array<CameraTakeGap> Gaps;         ///< Holds and cuts in time order.
    foundation::Array<CameraTakeMarkReport> Marks; ///< One entry for each take mark.
};

/// Convert a take into a new sequence camera with position and rotation keys, and select it for the take's duration.
///
/// Poses go through the same evaluator as live tracking. Keys land on whole ticks, hold through each gap and cut when
/// tracking resumes; each cut is also a camera selection boundary, so it shows in the timeline. The playback range
/// grows when the take is longer. Existing cameras, their keys and the selection outside the take stay unchanged.
/// @param take Valid take.
/// @param settings Placement, calibration, stabilization and key bounds.
/// @param inoutDocument Replaced only on Success.
/// @param outReport Replaced on every call; partial after a rejection.
/// @param outError Replaced on every call; its Reason states the repair.
/// @return Success; Malformed for an invalid take; InvalidSequence for settings, times or budgets that cannot be met;
/// a validation failure or OutOfMemory.
[[nodiscard]] SequenceContentStatus TryImportCameraTake(const CameraTake& take,
                                                        const CameraTakeImport& settings,
                                                        SequenceDocument& inoutDocument,
                                                        CameraTakeReport& outReport,
                                                        SequenceContentError& outError) noexcept;
} // namespace ludus::content::sequence_content
