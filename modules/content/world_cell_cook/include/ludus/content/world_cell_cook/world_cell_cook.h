#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/content.h>
#include <ludus/content/world_cell_cook/world_cell_partition.h>
#include <ludus/content/world_cells/world_cells.h>

#include <string_view>

/// @file
/// Automatic partition of a saved World into spatial cells (Ludus::WorldCellCook).
///
/// The cook is a pure function of its input: it neither reads the previous manifest nor depends on
/// the order of objects, references, dependencies or assets, so repeating it, or reordering the
/// source, gives identical bytes. The rules are in docs/architecture/world-partition.md, "Cook
/// a World into cells".
namespace ludus::content::world_cell_cook
{
/// Generator version written to cooked manifests; changes whenever output changes for unchanged inputs.
inline constexpr uint32 WORLD_CELL_COOK_GENERATOR_VERSION = 1;
/// Default most cells the rectangle around one dependency group may touch, for example 4 by 4.
inline constexpr uint32 DEFAULT_MAXIMUM_GROUP_CELLS = 16;
/// Largest admitted WorldCellCookSettings::MaximumGroupCells.
inline constexpr uint32 LARGEST_MAXIMUM_GROUP_CELLS = 4096;
/// Most problems one report lists; WorldCellCookReport::ProblemCount counts all of them.
inline constexpr usize MAX_REPORTED_PROBLEMS = 256;

/// Where an object may live.
enum class WorldCellObjectScope : uint8
{
    Spatial,   ///< Belongs to the cells its bounds touch.
    WorldWide, ///< Always loaded: no bounded location, or whole-World state.
    Pinned,    ///< Always loaded: the author pinned it.
};

/// @brief One reference of an object. Strings are borrowed.
struct WorldCellReferenceInput final
{
    std::string_view Relation; ///< Name of the referring field, for example "light.fixtureMesh".
    std::string_view Target;   ///< ID of the target.
    world_cells::WorldCellReferenceKind Kind = world_cells::WorldCellReferenceKind::Required; ///< Kind.
};

/// @brief One content dependency of an object. Strings are borrowed.
struct WorldCellDependencyInput final
{
    std::string_view Asset; ///< ID of an asset in WorldCellCookInput::Assets.
    /// Whether activation waits for it.
    world_cells::WorldCellDependencyLevel Level = world_cells::WorldCellDependencyLevel::Required;
};

/// @brief One saved World object. Borrowed storage must outlive the cook call.
struct WorldCellObjectInput final
{
    std::string_view Id;                                                ///< Unique persistent ID.
    WorldCellObjectScope Scope = WorldCellObjectScope::Spatial;         ///< Where the object may live.
    math::Vector3d Pivot{};                                             ///< Pivot in metres, in the World root frame.
    math::Vector3d Minimum{};                                           ///< Lowest corner of the bounds.
    math::Vector3d Maximum{};                                           ///< Highest corner of the bounds, inclusive.
    Digest SourceDigest{};                                              ///< Identity of the object's authored state.
    foundation::BorrowedView<const WorldCellReferenceInput> References; ///< References in any order.
    foundation::BorrowedView<const WorldCellDependencyInput> Dependencies; ///< Dependencies in any order.
};

/// @brief One immutable content artifact that objects may depend on. Strings are borrowed.
struct WorldCellAssetInput final
{
    std::string_view Id;   ///< Unique content ID.
    std::string_view Kind; ///< Content kind, for example "mesh".
    Digest Key{};          ///< Immutable content key.
    uint64 Bytes = 0;      ///< Stored bytes.
};

/// @brief A saved World. Borrowed storage must outlive the cook call.
struct WorldCellCookInput final
{
    std::string_view WorldId;                                     ///< ID of the World.
    Digest SettingsDigest{};                                      ///< Identity of World state outside its objects.
    foundation::BorrowedView<const WorldCellObjectInput> Objects; ///< Objects in any order.
    foundation::BorrowedView<const WorldCellAssetInput> Assets;   ///< Assets in any order; unused ones are ignored.
};

/// @brief Largest dependency group the cook accepts.
struct WorldCellCookSettings final
{
    /// Most cells the rectangle around a group may touch, 1..LARGEST_MAXIMUM_GROUP_CELLS.
    uint32 MaximumGroupCells = DEFAULT_MAXIMUM_GROUP_CELLS;
    /// Most bytes of distinct dependencies in a group; unlimited by default.
    uint64 MaximumGroupBytes = ~uint64{0};
};

/// Result of a cook.
enum class WorldCellCookStatus : uint8
{
    Ok,              ///< The manifest was written.
    InvalidArgument, ///< A view or setting violates the API contract, or the partition broke its own contract.
    InvalidWorld,    ///< The World has the reported problems.
    OversizedGroup,  ///< Dependency groups exceed the settings; the report names their members and a repair.
    LimitExceeded,   ///< The World exceeds a manifest format limit.
    OutOfMemory,     ///< An allocation failed.
};

/// What is wrong with one record of the input.
enum class WorldCellProblemKind : uint8
{
    ObjectId,          ///< Object: its ID is empty or longer than MAX_STRING_BYTES.
    DuplicateObject,   ///< Object: another object has the same ID.
    ObjectBounds,      ///< Object: its pivot or bounds are not finite, or are inverted.
    ObjectOutOfRange,  ///< Object: it lies outside the partition's address range.
    ReferenceText,     ///< Item is a reference: its relation or target is empty or too long.
    MissingTarget,     ///< Item is a reference: no object has the target's ID.
    MissingDependency, ///< Item is a dependency: no asset has its ID.
    AssetText,         ///< Object is an asset index: its ID or kind is empty or too long.
    DuplicateAsset,    ///< Object is an asset index: another asset has the same ID.
};

/// @brief One problem, by input index.
struct WorldCellProblem final
{
    WorldCellProblemKind Kind = WorldCellProblemKind::ObjectId; ///< What is wrong.
    usize Object = 0;                                           ///< Input object, or asset where Kind says so.
    usize Item = 0; ///< Reference or dependency of the object where Kind names one; otherwise zero.
};

/// @brief One dependency group that exceeds the settings.
struct WorldCellOversizedGroup final
{
    usize Anchor = 0;             ///< Input index of the group's anchor.
    usize FirstMember = 0;        ///< Index of the group's first member in WorldCellCookReport::Members.
    usize MemberCount = 0;        ///< Members, the anchor included.
    uint64 Cells = 0;             ///< Cells the rectangle around the group touches.
    uint64 Bytes = 0;             ///< Bytes of the group's distinct dependencies.
    bool HasTooManyCells = false; ///< Whether Cells exceeds the settings.
    bool HasTooManyBytes = false; ///< Whether Bytes exceeds the settings.
};

/// @brief Why a cook failed, by input index.
struct WorldCellCookReport final
{
    WorldCellCookStatus Status = WorldCellCookStatus::Ok; ///< Same value as the returned status.
    foundation::Array<WorldCellProblem> Problems;         ///< Problems of InvalidWorld, at most MAX_REPORTED_PROBLEMS.
    usize ProblemCount = 0;                               ///< Every problem, including unlisted ones.
    foundation::Array<WorldCellOversizedGroup> Groups;    ///< Groups of OversizedGroup, by anchor ID.
    foundation::Array<usize> Members;                     ///< Input indices of the groups' members.
    /// Objects of OversizedGroup, by ID, that make every group fit once all of them are pinned.
    foundation::Array<usize> SuggestedPins;
    /// Encoder or validation detail of LimitExceeded; otherwise default.
    world_cells::WorldCellDiagnostic Diagnostic{};
};

/// @brief Partitions a World into cells and writes its LUWCM manifest.
/// @param input Saved World.
/// @param partition Strategy that addresses the cells.
/// @param settings Largest accepted dependency group.
/// @param outManifest Receives the manifest; unchanged on failure, so a caller keeps its previous one.
/// @param outReport Receives the status and, on failure, the problems, oversized groups and repair.
/// @return Ok or the reason nothing was written.
[[nodiscard]] WorldCellCookStatus CookWorldCells(const WorldCellCookInput& input,
                                                 const WorldCellPartition& partition,
                                                 const WorldCellCookSettings& settings,
                                                 foundation::Array<uint8>& outManifest,
                                                 WorldCellCookReport& outReport) noexcept;
} // namespace ludus::content::world_cell_cook
