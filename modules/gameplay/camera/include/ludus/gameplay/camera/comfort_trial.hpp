#pragma once

/// @file
/// @brief One repeatable route for comparing camera comfort and follow settings.
///
/// The route has a fixed-tick target path, a recorded look input, one action and one optional camera-only impulse.
/// Two runs differ only in the presentation settings under comparison, so a change in the authoritative results is a
/// defect and a change in the measurements belongs to the setting. The Editor's Camera composition panel and the
/// installed SDK consumer replay it. See "Comfort and follow trial" in docs/architecture/camera-systems.md.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/camera.hpp>
#include <ludus/gameplay/camera/composition.hpp>
#include <ludus/gameplay/camera/control.hpp>
#include <ludus/gameplay/camera/director.hpp>

namespace ludus::gameplay::camera
{
/// Fixed simulation rate of the route.
inline constexpr foundation::uint32 CAMERA_TRIAL_TICKS_PER_SECOND = 60;
/// Tick that turns the travel direction a quarter turn left at full speed. No look input accompanies it.
inline constexpr foundation::uint32 CAMERA_TRIAL_TURN_TICK = 90;
/// First tick of the recorded manual look, a quarter turn left.
inline constexpr foundation::uint32 CAMERA_TRIAL_LOOK_TICK = 180;
/// First tick after the recorded manual look.
inline constexpr foundation::uint32 CAMERA_TRIAL_LOOK_END_TICK = 210;
/// Tick that samples the action from the authoritative aim.
inline constexpr foundation::uint32 CAMERA_TRIAL_ACTION_TICK = 240;
/// Tick that emits the camera-only impulse.
inline constexpr foundation::uint32 CAMERA_TRIAL_IMPULSE_TICK = 270;
/// Last tick of the route.
inline constexpr foundation::uint32 CAMERA_TRIAL_END_TICK = 360;
/// Default framing band in image heights.
inline constexpr foundation::float32 DEFAULT_CAMERA_TRIAL_BAND = 0.05F;
/// Default travel speed in world units per second.
inline constexpr foundation::float32 DEFAULT_CAMERA_TRIAL_SPEED = 3.0F;

/// Part of the route a run is in, for relating an observation or a stop to its cause.
enum class CameraTrialEvent : foundation::uint8
{
    /// No run has started.
    None,
    /// Straight travel.
    Travel,
    /// Travel after the sudden direction change, without look input.
    TravelChange,
    /// The recorded manual look is being applied.
    ManualLook,
    /// Travel along the new view direction, including the action.
    Follow,
    /// From the impulse tick to the end of the route. The control run without an impulse reports it too.
    Impulse,
    /// The route completed.
    Finished,
};

/// Presentation settings and placement of one run. The route itself is fixed.
struct CameraTrialSettings final
{
    /// Target position at the start, in world units.
    foundation::math::Vector3d StartWorld{};
    /// Initial authoritative aim. Travel starts along its heading.
    CameraControlView StartView{};
    /// Finite positive travel speed in world units per second.
    foundation::float32 SpeedPerSecond = DEFAULT_CAMERA_TRIAL_SPEED;
    /// Orbit rig that follows the target. Damping.PivotSmoothTimeSeconds is the positional follow lag. The recipe
    /// must be Orbit with framing disabled. Collision needs queries in TryAdvance.
    CameraRigDefinition Rig{};
    /// Comfort multipliers at the start.
    CameraComfortSettings Comfort{};
    /// Whether the impulse tick emits Impulse; false is the control run.
    bool HasImpulse = true;
    /// Impulse of the route. The trial assigns its event identity.
    CameraImpulse Impulse{};
    /// Finite positive distance, in image heights, from the target's starting image position that counts as framed.
    foundation::float32 FramingBand = DEFAULT_CAMERA_TRIAL_BAND;
};

/// Measurements and authoritative results of a run so far.
struct CameraTrialReport final
{
    /// Part of the route, retained after a stop.
    CameraTrialEvent Event = CameraTrialEvent::None;
    /// Completed simulation ticks.
    foundation::uint64 Tick = 0;
    /// Whether Stop ended the run before the route completed.
    bool IsStopped = false;
    /// Target position shown by the latest update, in world units.
    foundation::math::Vector3d TargetWorld{};
    /// Authoritative aim after the completed ticks.
    CameraControlView View{};
    /// Ticks that applied manual look input.
    foundation::uint32 LookTicks = 0;
    /// Whether the action tick completed.
    bool HasAction = false;
    /// Authoritative aim sampled by the action.
    CameraControlView ActionView{};
    /// Target position at the action, in world units.
    foundation::math::Vector3d ActionOriginWorld{};
    /// Largest distance after the travel change, in image heights, of the target from its starting image position.
    /// Measured with the stable camera, so presentation effects do not count.
    foundation::float64 PeakDisplacement = 0;
    /// Whether the target is inside the framing band in the latest update.
    bool IsInsideBand = true;
    /// Presentation seconds from the travel change to the last update outside the band; zero if it never left.
    foundation::float64 SettleSeconds = 0;
    /// Cuts after the first publication.
    foundation::uint32 CutCount = 0;
    /// Cause of the latest of those cuts.
    CameraCutReason LastCut = CameraCutReason::None;
    /// Updates in which final safety discarded the impulse.
    foundation::uint32 SuppressedEffectCount = 0;
};

/// @brief Runs the route: fixed ticks, the caller's presentation clock and one CameraDirector.
///
/// Plain value with fixed storage and no allocation; one owner thread. Authoritative state depends only on the
/// completed tick, never on the presentation rate, the rig or the comfort settings.
class CameraComfortTrial final
{
public:
    /// Start a run, replacing any previous run.
    /// @return InvalidInput for malformed settings, a non-orbit or framing rig, or an impulse AddImpulse would
    /// reject. Failure keeps the previous run.
    [[nodiscard]] CameraStatus TryStart(const CameraTrialSettings& settings) noexcept;

    /// Change the comfort multipliers of the run; measurements and authoritative state continue.
    /// @return InvalidInput outside [0, 1], preserving the previous multipliers.
    [[nodiscard]] CameraStatus TrySetComfort(const CameraComfortSettings& settings) noexcept;

    /// Advance the presentation clock, complete the due ticks and publish a camera.
    /// @param deltaSeconds Finite nonnegative presentation seconds. A longer hitch is clamped to
    /// DEFAULT_CAMERA_MAXIMUM_DELTA_SECONDS.
    /// @param viewportAspect Finite positive drawable width divided by height.
    /// @param queriesOrNull Occluder snapshot, required when the rig enables collision; borrowed for this call.
    /// @param outSample Replaced only on Success.
    /// @param traceOrNull Optional director checkpoint, replaced only on Success.
    /// @return NoSelection without a running route, InvalidInput, or the director's failure. Failure changes nothing.
    /// @note The update that completes the last tick succeeds and ends the run.
    [[nodiscard]] CameraStatus TryAdvance(foundation::float64 deltaSeconds,
                                          foundation::float32 viewportAspect,
                                          const CameraCollisionQueries* queriesOrNull,
                                          CameraSample& outSample,
                                          CameraDirectorTrace* traceOrNull = nullptr) noexcept;

    /// End the run and keep its report, including the event in progress. No effect without a running route.
    void Stop() noexcept;

    /// Whether TryAdvance can continue the route.
    [[nodiscard]] bool IsRunning() const noexcept;

    /// Report of the current or last run.
    [[nodiscard]] const CameraTrialReport& GetReport() const noexcept;

private:
    [[nodiscard]] CameraStatus tryCompleteTick() noexcept;
    void measure(const CameraDirectorTrace& trace,
                 foundation::math::Vector3d targetWorld,
                 foundation::float32 viewportAspect) noexcept;

    CameraTrialSettings mSettings{};
    CameraDirector mDirector;
    CameraTrialReport mReport{};
    foundation::math::Vector3d mPreviousWorld{};
    foundation::math::Vector3d mCurrentWorld{};
    foundation::float64 mTickRemainderSeconds = 0;
    foundation::float64 mSecondsSinceTurn = 0;
    foundation::math::Vector2 mReferenceImage{};
    bool mHasReference = false;
    bool mIsRunning = false;
};
} // namespace ludus::gameplay::camera
