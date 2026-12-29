#pragma once

// A synthetic element provider for the World Data tests, independent of CSG. Each post of a fence yields a left
// and a right edge. A gate entity can shift the edges of a fence that names it.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/content.h>
#include <ludus/runtime/world_data/elements.hpp>
#include <ludus/runtime/world_data/session.hpp>

#include "knife_world.hpp"

#include <string_view>

namespace ludus::runtime::world_data::tests
{
inline constexpr usize MAX_POSTS = 12;
inline constexpr usize EDGES_PER_POST = 2;
inline constexpr usize MAX_FENCE_EDGES = 16;
inline constexpr usize EDGE_STRIDE = 48;
inline constexpr usize EDGE_FIELD_COUNT = 5;
inline constexpr usize EDGE_CAPACITY = 8;
inline constexpr usize EDGE_BOUND = 64;
inline constexpr usize SIDE_OFFSET = 28;
inline constexpr usize TINT_OFFSET = 32;
inline constexpr WorldRecordKey EDGE_KEY{content::render_graph_format::ShaderTarget::Metal, {{2}}};

struct FenceEntity final
{
    content::ResourceId Key;
    content::ResourceId Parent;
    /// Entity that shifts the edges, or empty.
    content::ResourceId Gate;
    Vector3 Position{0, 0, 0};
    Vector3 Scale{1, 1, 1};
    /// Rotation about Z.
    float32 Angle = 0;
    float64 Width = 0.25;
    float64 Tint = 1;
    /// Stable post IDs in build order. Their positions follow the IDs, not the order.
    StaticArray<uint32, MAX_POSTS> Posts{};
    usize PostCount = 0;
    /// Parts that have no edge.
    usize CurveCount = 0;
    bool IsFence = true;
    /// Whether the geometry has no edge enumeration at all.
    bool IsMesh = false;
};

/// Ways in which a provider can break its contract.
enum class ProviderFault : uint8
{
    None,
    RepeatedKey,
    ExceededBound,
    LongNormal,
    MissingLane,
    InvisibleRefusal, ///< Ignores a refused element and reports success.
};

class FenceWorld final : public WorldDataSource, public WorldElementProvider
{
public:
    FenceEntity& Add(std::string_view key, usize postCount, std::string_view parent = {});
    void Remove(std::string_view key);
    [[nodiscard]] FenceEntity& Get(std::string_view key);

    [[nodiscard]] content::identity_records::IdentityRecordStatus
    Select(const content::identity_records::WorldQuery& query,
           content::identity_records::WorldQueryResult& outResult,
           content::identity_records::IdentityRecordError& outError) noexcept override;
    [[nodiscard]] WorldDataStatus ReadParent(std::string_view entity, content::ResourceId& outParent) noexcept override;
    [[nodiscard]] WorldDataStatus ReadPose(std::string_view entity, Affine3& outEntityToWorld) noexcept override;
    [[nodiscard]] WorldDataStatus
    ReadProperty(const WorldPropertyPath& path, HostType type, BorrowedView<HostValue> outLanes) noexcept override;

    [[nodiscard]] BorrowedView<const WorldElementOperation> GetOperations() const noexcept override;
    [[nodiscard]] WorldDataStatus
    Inspect(usize operation, std::string_view entity, WorldElementInspection& outInspection) noexcept override;
    [[nodiscard]] WorldDataStatus
    Extract(usize operation, std::string_view entity, WorldElementWriter& inoutWriter) noexcept override;

    /// Ascending by key.
    Array<FenceEntity> Entities;
    ProviderFault Fault = ProviderFault::None;

private:
    [[nodiscard]] const FenceEntity* findOrNull(std::string_view key) const noexcept;
};

/// Key of one edge, derived from what generates it.
[[nodiscard]] content::Digest MakeEdgeKey(uint32 post, uint32 side);

/// All fences, expanded into edges in World space.
[[nodiscard]] WorldDataDeclaration MakeEdgeDeclaration(FenceWorld& inoutWorld, usize capacity = EDGE_CAPACITY);

/// Read one packed lane.
[[nodiscard]] float32 ReadFloat(const WorldDataRecords& records, usize row, usize offset);
[[nodiscard]] uint32 ReadWord(const WorldDataRecords& records, usize row, usize offset);

/// Require bytes, owners and counts to equal a full extraction by a new session, including its failure.
void RequireFullElementParity(FenceWorld& inoutWorld,
                              const WorldDataSession& session,
                              const WorldDataDeclaration& declaration);

/// Require a version to describe exactly how its members and row owners differ from an earlier one.
void RequireIdentityChanges(const WorldDataRecords& before, const WorldDataRecords& after);

/// One session with a consumer that patches changed rows.
struct FenceFixture final
{
    FenceWorld World;
    WorldDataDeclaration Declaration;
    WorldDataSession Session;
    Mirror Consumer;
    uint64 Frame = 0;

    /// Declare the fences. Set up the World and the declaration, then call Activate. A reference to an entity
    /// ends with the next Add or Remove.
    FenceFixture();
    void Activate(WorldDataJobRunner* inoutRunnerOrNull = nullptr);
    void Commit(const WorldChange& change);
    /// Commit a change of the fence component of one entity.
    void CommitEdit(std::string_view entity);
    void Replace();
    /// Present, then compare the version and the consumer's copy with a full extraction.
    WorldDataRecords Present();
    /// Present a failure and require the last complete version to survive it.
    WorldDataError PresentFailure();
};
} // namespace ludus::runtime::world_data::tests
