#include "residency.h"
#include <limits>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::world_demo::cells
{
namespace
{
constexpr usize DEPENDENCY_COUNT = 3;
constexpr usize COORDINATE_MODULUS = 256;
constexpr std::string_view PATHS[][DEPENDENCY_COUNT] = {
    {"first-room/entities", "first-room/collision", "first-room/visual"},
    {"second-room/entities", "second-room/collision", "second-room/visual"},
};
constexpr usize PAYLOAD_BYTES[] = {ENTITY_BYTES, COLLISION_BYTES, COLOR_BYTES};

float32 DecodeMetres(uint8 value) noexcept
{
    const int32 signedValue =
        value < COORDINATE_MODULUS / 2 ? value : static_cast<int32>(value) - static_cast<int32>(COORDINATE_MODULUS);
    return static_cast<float32>(signedValue) * 0.5F;
}
bool ReadSymbol(const uint8* bytes, Name& outName) noexcept
{
    Name name{};
    bool hasEnd = false;
    for (usize index = 0; index < SYMBOL_BYTES; ++index)
    {
        const char letter = static_cast<char>(bytes[index]);
        if (letter == 0)
        {
            hasEnd = true;
        }
        else if (hasEnd == true || ((letter < 'a' || letter > 'z') && (letter < 'A' || letter > 'Z') &&
                                    (letter < '0' || letter > '9') && letter != '-'))
        {
            return false;
        }
        name.Text[index] = letter;
    }
    if (hasEnd == false || name.View().empty() == true)
    {
        return false;
    }
    outName = name;
    return true;
}
} // namespace
bool ShouldPrepareNeighbor(float32 distanceMetres, float32 closingMetresPerTick, uint32 horizonTicks) noexcept
{
    return closingMetresPerTick > 0 && distanceMetres <= closingMetresPerTick * static_cast<float32>(horizonTicks);
}
bool Residency::RequestCell(Cell destination, uint8 revision, Request& outRequest) noexcept
{
    if ((destination != Cell::First && destination != Cell::Second) || revision == 0 || mWorld == 0 ||
        mGeneration == std::numeric_limits<uint64>::max() || mRetiring.IsExpired() == false)
    {
        return false;
    }
    if (mCandidate.Get() != nullptr && mCandidate->Identity.Destination == destination &&
        mCandidate->Identity.Revision == revision)
    {
        outRequest = mCandidate->Identity;
        return true;
    }
    if (mCandidate.Get() == nullptr &&
        TryMakeShared<CellData>(GetSystemAllocationDomain(), mCandidate) != OwnershipStatus::Ok)
    {
        return false;
    }
    *mCandidate = {};
    mCandidate->Identity = {mWorld, destination, ++mGeneration, revision};
    outRequest = mCandidate->Identity;
    return true;
}
void Residency::Cancel() noexcept
{
    mCandidate.Reset();
}

bool ReadDependency(const Request& request,
                    Dependency part,
                    const foundation::filesystem::Provider& pack,
                    Completion& outCompletion) noexcept
{
    if (request.Destination > Cell::Second || part > Dependency::Visual)
    {
        return false;
    }
    const usize index = static_cast<usize>(part);
    const usize size = HEADER_BYTES + PAYLOAD_BYTES[index];
    foundation::filesystem::ProviderFile* fileOrNull = nullptr;
    if (pack.OpenRead(PATHS[static_cast<usize>(request.Destination)][index], fileOrNull).Succeeded() == false)
    {
        return false;
    }
    core::UniquePtr<foundation::filesystem::ProviderFile> file(fileOrNull);
    Completion result{ .Identity = request, .Part = part, .Size = size };
    if (file->Size() != size)
    {
        return false;
    }
    const foundation::filesystem::ReadResult read = file->ReadAt(0, {result.Bytes.GetData(), size});
    if (read.Outcome.Succeeded() == false || read.BytesRead != size ||
        std::string_view(reinterpret_cast<const char*>(result.Bytes.GetData()), MAGIC.size()) != MAGIC ||
        result.Bytes[MAGIC.size()] != static_cast<uint8>(request.Destination) ||
        result.Bytes[MAGIC.size() + 1] != index || result.Bytes[MAGIC.size() + 2] != request.Revision)
    {
        return false;
    }
    outCompletion = result;
    return true;
}
bool Residency::Deliver(const Completion& completion) noexcept
{
    if (mCandidate.Get() == nullptr || completion.Identity != mCandidate->Identity ||
        completion.Part > Dependency::Visual ||
        completion.Size != HEADER_BYTES + PAYLOAD_BYTES[static_cast<usize>(completion.Part)])
    {
        return false;
    }
    CellData& data = *mCandidate;
    const Dependency part = completion.Part;
    const uint8* payload = completion.Bytes.GetData() + HEADER_BYTES;
    switch (part)
    {
        case Dependency::Entities: {
            Name player{};
            Name guard{};
            Name target{};
            if (data.Player.View().empty() == false || ReadSymbol(payload, player) == false ||
                ReadSymbol(payload + SYMBOL_BYTES, guard) == false ||
                ReadSymbol(payload + 2 * SYMBOL_BYTES, target) == false || player != target || player == guard ||
                (mActive.Get() != nullptr && player != mPlayer.Id))
            {
                return false;
            }
            data.Player = player;
            data.Guard = guard;
            data.Target = target;
            data.Spawn = {DecodeMetres(payload[ENTITY_BYTES - 2]), DecodeMetres(payload[ENTITY_BYTES - 1])};
            break;
        }
        case Dependency::Collision: {
            const Vec2 extent{DecodeMetres(payload[2]), DecodeMetres(payload[COLLISION_BYTES - 1])};
            if (data.HasCollision == true || extent.X <= 0 || extent.Y <= 0)
            {
                return false;
            }
            data.Floor = { .Center = {DecodeMetres(payload[0]), DecodeMetres(payload[1])}, .HalfExtent = extent };
            data.HasCollision = true;
            break;
        }
        case Dependency::Visual:
            if (data.HasVisual == true)
            {
                return false;
            }
            for (usize channel = 0; channel < COLOR_BYTES; ++channel)
            {
                data.Color[channel] = payload[channel];
            }
            data.HasVisual = true;
            break;
    }
    data.PayloadBytes += completion.Size;
    return true;
}
bool Residency::IsReady() const noexcept
{
    return mCandidate.Get() != nullptr && mCandidate->HasCollision == true &&
           mCandidate->Player.View().empty() == false;
}
bool Residency::CommitTeleport() noexcept
{
    if (IsReady() == false)
    {
        return false;
    }
    mRetiring = mActive;
    mActive = Move(mCandidate);
    mPlayer.Id = mActive->Player;
    mPlayer.Membership = mActive->Identity.Destination;
    mPlayer.Position = mActive->Spawn;
    ++mPlayer.Transfers;
    return true;
}
SharedPtr<const CellData> Residency::AcquireActive() const noexcept
{
    return mActive;
}
bool Residency::ContainsGuard(Cell cell, const Name& id) const noexcept
{
    return mActive.Get() != nullptr && mActive->Identity.Destination == cell && mActive->Guard == id;
}
bool Residency::ContainsFloorPoint(Cell cell, Vec2 position) const noexcept
{
    if (mActive.Get() == nullptr || mActive->Identity.Destination != cell)
    {
        return false;
    }
    const Box& floor = mActive->Floor;
    return position.X >= floor.Center.X - floor.HalfExtent.X && position.X <= floor.Center.X + floor.HalfExtent.X &&
           position.Y >= floor.Center.Y - floor.HalfExtent.Y && position.Y <= floor.Center.Y + floor.HalfExtent.Y;
}
const PlayerRecord* Residency::FindPlayer(const Name& id) const noexcept
{
    return mActive.Get() != nullptr && mPlayer.Id == id ? &mPlayer : nullptr;
}
usize Residency::GetLiveStorageBytes() const noexcept
{
    const usize active = mActive.Get() == nullptr ? 0 : sizeof(CellData);
    const usize preparing = mCandidate.Get() == nullptr ? 0 : sizeof(CellData);
    const usize retiring = mRetiring.IsExpired() == true ? 0 : sizeof(CellData);
    return active + preparing + retiring;
}
usize Residency::GetLiveBytes() const noexcept
{
    const SharedPtr<const CellData> retired = mRetiring.Lock();
    return (retired.Get() == nullptr ? 0 : retired->PayloadBytes) +
           (mCandidate.Get() == nullptr ? 0 : mCandidate->PayloadBytes) +
           (mActive.Get() == nullptr ? 0 : mActive->PayloadBytes);
}
} // namespace ludus::world_demo::cells
