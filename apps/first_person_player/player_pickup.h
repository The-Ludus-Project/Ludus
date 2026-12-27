#pragma once

#include "player_route.h"
#include "player_scene.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/playable_world/playable_snapshot.h>
#include <ludus/gameplay/traversal/walking_controller.h>

namespace ludus::first_person
{
// A visit borrows its grant from the session. Object indices never cross a World change.
struct PickupBinding final
{
    WorldPickup& Grant;
    foundation::Array<foundation::usize> Objects;
    bool IsCollected = false;

    void SetExcluded(bool isExcluded, PlayerScene& inoutScene) const noexcept;
    void Finish(bool hasAcceptedScene, PlayerScene& inoutScene) noexcept;
};

class PlayerPickups final
{
public:
    // Resolve all parts before applying retained exclusions to the candidate scene.
    [[nodiscard]] bool Open(foundation::BorrowedView<WorldPickup> grants,
                            const PlayableSnapshot& snapshot,
                            PlayerScene& inoutScene,
                            WorldPickup* flashlightOrNull = nullptr) noexcept;
    [[nodiscard]] PickupBinding* FindReachableOrNull(foundation::math::Vector3d eyeWorld,
                                                     const gameplay::traversal::WalkingController& walk) noexcept;

private:
    foundation::Array<PickupBinding> mBindings;
};
} // namespace ludus::first_person
