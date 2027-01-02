#pragma once

#include "player_scene.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/gameplay/camera/camera.hpp>
#include <ludus/graphics/renderer/views.hpp>

namespace ludus::first_person
{
/// Point a player view at a pose with the player's depth range. Other members of the view stay unchanged.
/// @param viewportAspect Width over height.
/// @return False without a change when the pose or field of view cannot form a projection.
[[nodiscard]] bool TryAimPlayerView(const gameplay::camera::CameraPose& pose,
                                    foundation::float32 verticalFov,
                                    foundation::float32 viewportAspect,
                                    graphics::renderer::ViewDescription& inoutView) noexcept;

/// Plays saved camera clips in place of the walking view, from cooked keys alone.
///
/// Interact starts the closest shot in reach and a second press leaves it. Every view is sampled at an absolute shot
/// time, so seeking and replaying give the same images as playing. The walking view returns when a shot ends, is left,
/// or cannot be sampled. All calls belong to the game thread.
class PlayerCameraShots final
{
public:
    PlayerCameraShots() noexcept;
    ~PlayerCameraShots() noexcept;

    /// Admit the snapshot's camera clips, the sequences without objects. The snapshot must outlive this object.
    [[nodiscard]] bool Open(const PlayableSnapshot& snapshot) noexcept;
    /// Squared distance to the closest shot in reach of the eye, or `limit` when none is closer.
    [[nodiscard]] foundation::float64 GetReachableDistanceSquared(const foundation::math::Vector3d& eyeWorld,
                                                                  foundation::float64 limit) const noexcept;
    /// Start the closest shot in reach from its first frame. Returns false when no shot is in reach.
    [[nodiscard]] bool Start(const foundation::math::Vector3d& eyeWorld,
                             foundation::float64 simulationSeconds) noexcept;
    /// Leave the playing shot. The next Stage returns to the walking view.
    void Stop() noexcept;
    [[nodiscard]] bool IsPlaying() const noexcept;
    /// Move the playing shot by signed seconds, clamped to its range.
    void Seek(foundation::float64 seconds, foundation::float64 simulationSeconds) noexcept;
    /// Seconds from the start of the playing shot, or zero.
    [[nodiscard]] foundation::float64 GetShotSeconds(foundation::float64 simulationSeconds) const noexcept;
    /// Sample the playing shot for the next frame.
    /// @param viewportAspect Width over height, for clips with physical camera settings.
    /// @return Whether the view changed since the last accepted frame.
    [[nodiscard]] bool Stage(foundation::float64 simulationSeconds, foundation::float32 viewportAspect) noexcept;
    /// Keep the staged view after its frame was accepted. A rejected frame keeps the previous view and ends the shot.
    void Finish(bool hasAcceptedView) noexcept;
    /// The staged view, or null for the walking view.
    [[nodiscard]] const gameplay::camera::CameraSample* GetViewOrNull() const noexcept;
    /// Whether any shot has played to its last frame.
    [[nodiscard]] bool HasCompletedShot() const noexcept;

private:
    struct State;
    foundation::UniquePtr<State> mState;
};
} // namespace ludus::first_person
