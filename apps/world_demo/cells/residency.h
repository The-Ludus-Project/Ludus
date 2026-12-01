#pragma once
#include "../internal/level.h"
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/pack.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>

namespace ludus::world_demo::cells
{
enum class Cell : uint8
{
    First,
    Second
};
enum class Dependency : uint8
{
    Entities,
    Collision,
    Visual
};
struct Request final
{
    uint64 World = 0;
    Cell Destination{};
    uint64 Generation = 0;
    uint8 Revision = 1;
    constexpr bool operator==(const Request&) const noexcept = default;
};
struct CellData final
{
    Request Identity{};
    Name Player{};
    Name Guard{};
    Name Target{};
    Vec2 Spawn{};
    Box Floor{};
    static constexpr usize COLOR_CHANNELS = 3;
    uint8 Color[COLOR_CHANNELS]{};
    usize PayloadBytes = 0;
    bool HasCollision = false;
    bool HasVisual = false;
};
inline constexpr usize SYMBOL_BYTES = sizeof(Name::Text);
inline constexpr usize ENTITY_SYMBOLS = 3;
inline constexpr usize ENTITY_BYTES = SYMBOL_BYTES * ENTITY_SYMBOLS + 2;
inline constexpr usize COLLISION_BYTES = 4;
inline constexpr usize COLOR_BYTES = sizeof(CellData::Color);
inline constexpr std::string_view MAGIC = "LC01";
inline constexpr usize HEADER_FIELDS = 3;
inline constexpr usize HEADER_BYTES = MAGIC.size() + HEADER_FIELDS;

struct Completion final
{
    Request Identity{};
    Dependency Part{};
    StaticArray<uint8, HEADER_BYTES + ENTITY_BYTES> Bytes{};
    usize Size = 0;
};
// Captures verified pack bytes and the original request identity. Delivery may be delayed past cancellation.
[[nodiscard]] bool ReadDependency(const Request& request,
                                  Dependency part,
                                  const foundation::filesystem::Provider& pack,
                                  Completion& outCompletion) noexcept;
// One session owns one persistent player. Cell-local guards reference the player by authored name.
struct PlayerRecord final
{
    Name Id{};
    Cell Membership{};
    Vec2 Position{};
    uint64 Transfers = 0;
};
// Distance is measured along the player's route. A negative closing speed withdraws speculative demand.
[[nodiscard]] bool
ShouldPrepareNeighbor(float32 distanceMetres, float32 closingMetresPerTick, uint32 horizonTicks) noexcept;

class Residency final
{
public:
    explicit Residency(uint64 worldIdentity) noexcept : mWorld(worldIdentity) {}
    Residency(const Residency&) = delete;
    Residency& operator=(const Residency&) = delete;
    [[nodiscard]] bool RequestCell(Cell destination, uint8 revision, Request& outRequest) noexcept;
    void Cancel() noexcept;
    [[nodiscard]] bool Deliver(const Completion& completion) noexcept;
    [[nodiscard]] bool IsReady() const noexcept;
    // Sole writer of gameplay-visible state. Called once between adjacent ticks.
    [[nodiscard]] bool CommitTeleport() noexcept;
    [[nodiscard]] SharedPtr<const CellData> AcquireActive() const noexcept;
    [[nodiscard]] bool ContainsGuard(Cell cell, const Name& id) const noexcept;
    [[nodiscard]] bool ContainsFloorPoint(Cell cell, Vec2 position) const noexcept;
    [[nodiscard]] const PlayerRecord* FindPlayer(const Name& id) const noexcept;
    [[nodiscard]] usize GetLiveStorageBytes() const noexcept;
    [[nodiscard]] usize GetLiveBytes() const noexcept;

private:
    SharedPtr<CellData> mCandidate;
    SharedPtr<const CellData> mActive;
    WeakPtr<const CellData> mRetiring;
    PlayerRecord mPlayer;
    uint64 mWorld;
    uint64 mGeneration = 0;
};
} // namespace ludus::world_demo::cells
