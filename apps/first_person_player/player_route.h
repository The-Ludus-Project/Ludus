#pragma once

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/strings/string.hpp>

#include <string_view>

namespace ludus::first_person
{
struct WorldDestination final
{
    std::string_view World;
    std::string_view Spawn;
};

struct WorldDoorway final
{
    std::string_view From;
    WorldDestination Destination;
    foundation::math::Vector3d CentreWorld;
    foundation::float64 ReachMetres = 0;
    foundation::Array<foundation::float32> FadeOut;
    foundation::Array<foundation::float32> FadeIn;
};

// Borrows a door from the session route. Only successful presentations consume samples.
class DoorwayTransition final
{
public:
    void Begin(const WorldDoorway& doorway) noexcept;
    [[nodiscard]] bool IsActive() const noexcept;
    [[nodiscard]] const WorldDestination* TakeDestinationOrNull() noexcept;
    [[nodiscard]] foundation::float32 GetOpacity() const noexcept;
    void OnPresented() noexcept;

private:
    enum class Phase : foundation::uint8
    {
        Idle,
        Cover,
        Load,
        Covered,
        Reveal,
    };
    const WorldDoorway* mDoorwayOrNull = nullptr;
    Phase mPhase = Phase::Idle;
    foundation::usize mSample = 0;
};

// One game-authored grant. Only session grants survive a change of World.
struct WorldPickup final
{
    std::string_view World;
    std::string_view Entity;
    foundation::math::Vector3d CentreWorld;
    foundation::float64 ReachMetres = 0;
    bool ShouldRetain = false;
    bool IsRetained = false;
};

// One session owns its route and grants. Stored views borrow the owned JSON.
class PlayerRoute final
{
public:
    [[nodiscard]] bool Load(std::string_view path) noexcept;
    [[nodiscard]] foundation::BorrowedView<WorldPickup> GetPickups() noexcept;
    [[nodiscard]] WorldDestination GetStart() const noexcept;
    [[nodiscard]] bool FindSnapshot(std::string_view world, foundation::String& outPath) const noexcept;
    [[nodiscard]] const WorldDoorway* FindDoorway(std::string_view from,
                                                  foundation::math::Vector3d eyeWorld) const noexcept;

private:
    struct WorldFile final
    {
        std::string_view Identity;
        std::string_view File;
    };
    [[nodiscard]] bool hasWorld(std::string_view world) const noexcept;

    foundation::parsing::JsonDocument mDocument;
    foundation::String mDirectoryPrefix;
    foundation::Array<WorldFile> mWorlds;
    foundation::Array<WorldDoorway> mDoorways;
    foundation::Array<WorldPickup> mPickups;
    WorldDestination mStart;
};
} // namespace ludus::first_person
