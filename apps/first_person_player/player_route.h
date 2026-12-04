#pragma once

#include <ludus/foundation/containers/array.hpp>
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
};

// An immutable, game-authored route table. Stored views borrow the owned JSON.
class PlayerRoute final
{
public:
    [[nodiscard]] bool Load(std::string_view path) noexcept;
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
    WorldDestination mStart;
};
} // namespace ludus::first_person
