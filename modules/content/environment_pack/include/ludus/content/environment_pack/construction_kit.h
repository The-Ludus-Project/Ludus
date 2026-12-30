#pragma once

// World building WB14: construction kits. A kit file (*.kit.json) describes modular pieces: their dimensions, the grade
// they can be laid at, the sockets where another piece connects, their meshes, collision and surface materials, style
// tags, and worn or abandoned variants. An assembly (*.kitassembly.json) joins pieces at their sockets. Packs and
// projects list both; the environment pack resolver merges them, applies the project's overrides and places every
// assembly, so an incompatible connector is reported before anything is installed.
// Contract: docs/architecture/open-world.md#construction-kits-wb14-implemented.
//
// Piece space is right-handed in metres with +Y up. A yaw or facing of 0 degrees looks along +Z and increases towards
// +X. Each piece's datum is its walking surface at Y = 0.

#include <ludus/foundation/base/core.h>

#include <ludus/content/content.h>
#include <ludus/content/environment_pack/environment_pack.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <string_view>

namespace ludus::content::environment_pack
{
/// Current schema version of construction kit files.
inline constexpr uint32 CONSTRUCTION_KIT_SCHEMA_VERSION = 1;
/// Current schema version of kit assembly files.
inline constexpr uint32 KIT_ASSEMBLY_SCHEMA_VERSION = 1;
/// File name suffix of a construction kit.
inline constexpr std::string_view CONSTRUCTION_KIT_SUFFIX = ".kit.json";
/// File name suffix of a kit assembly.
inline constexpr std::string_view KIT_ASSEMBLY_SUFFIX = ".kitassembly.json";
/// Merged kit of a project's packs and overrides, in the generated directory.
inline constexpr std::string_view ENVIRONMENT_KIT_FILE = "environment.kit.json";
/// Folder of the merged assemblies in the generated directory, with its separator. Files are named by assembly ID.
inline constexpr std::string_view ENVIRONMENT_ASSEMBLY_PREFIX = "assemblies/";

/// Most connector types of a kit.
inline constexpr usize MAX_KIT_CONNECTORS = 128;
/// Most surfaces of a kit.
inline constexpr usize MAX_KIT_SURFACES = 512;
/// Most pieces of a kit.
inline constexpr usize MAX_KIT_PIECES = 2048;
/// Most sockets of one piece.
inline constexpr usize MAX_KIT_PIECE_SOCKETS = 16;
/// Most mesh parts of one piece.
inline constexpr usize MAX_KIT_PIECE_PARTS = 16;
/// Most style tags of one piece.
inline constexpr usize MAX_KIT_PIECE_STYLES = 16;
/// Most placements of one assembly.
inline constexpr usize MAX_KIT_PLACEMENTS = 2048;
/// Largest coordinate or dimension of a piece, in metres.
inline constexpr float64 MAX_KIT_PIECE_METRES = 256.0;
/// Largest placement coordinate of an assembly, in metres.
inline constexpr float64 MAX_KIT_ASSEMBLY_METRES = 10000.0;
/// Steepest grade a piece may declare, in percent: 45 degrees, the walking controller's slope limit.
inline constexpr float64 MAX_KIT_GRADE_PERCENT = 100.0;
/// Largest distance between two joined sockets, in metres.
inline constexpr float64 KIT_JOINT_TOLERANCE_METRES = 0.01;
/// Largest deviation of two joined sockets from facing each other, in degrees.
inline constexpr float64 KIT_JOINT_TOLERANCE_DEGREES = 0.5;

/// @brief A connection type. Two sockets join only when they use the same connector.
struct KitConnector final
{
    PackIdentifier Id{};           ///< Connector name, unique in the merged kit.
    float64 WidthMetres = 0;       ///< Clear width of the opening or roadway.
    float64 ClearHeightMetres = 0; ///< Clear height above the walking surface.
};

/// @brief A named surface of the kit. Every part names a surface rather than a material, so a project replaces the
/// material of all of them at once.
struct KitSurface final
{
    PackIdentifier Id{};            ///< Surface name, unique in the merged kit.
    content::ResourceId Material{}; ///< Material resource.
};

/// @brief One place where another piece connects.
struct KitSocket final
{
    PackIdentifier Id{};                        ///< Socket name, unique in the piece.
    PackIdentifier Connector{};                 ///< Connector type.
    foundation::math::Vector3d PositionPiece{}; ///< Centre of the opening at floor height, in piece metres.
    float64 FacingDegrees = 0;                  ///< Direction out of the piece, in [0, 360).
};

/// @brief One mesh of a piece, in piece space.
struct KitPart final
{
    content::ResourceId Mesh{}; ///< Mesh resource. Its LOD chain is the pack's `lods` entry, as for a palette mesh.
    PackIdentifier Surface{};   ///< Surface that draws the mesh and its LOD levels.
    bool IsSolid = false;       ///< Whether the mesh's triangles collide.
};

/// @brief State of repair of a piece.
enum class KitCondition : uint8
{
    Intact,    ///< "intact": in use and maintained.
    Worn,      ///< "worn": used but weathered.
    Abandoned, ///< "abandoned": out of use and damaged.
};

/// Number of KitCondition values.
inline constexpr usize KIT_CONDITION_COUNT = 3;

/// @brief One modular piece.
struct KitPiece final
{
    PackIdentifier Id{};                           ///< Piece name, unique in the merged kit.
    content::MessageText Name{};                   ///< Display name.
    PackIdentifier Role{};                         ///< Use, for example "street", "crossing" or "farm".
    foundation::math::Vector3d MinimumPiece{};     ///< Lowest corner of the bounds of every part, in metres.
    foundation::math::Vector3d MaximumPiece{};     ///< Highest corner of the bounds of every part, in metres.
    float64 MinimumGradePercent = 0;               ///< Steepest fall the piece can be laid at; at most zero.
    float64 MaximumGradePercent = 0;               ///< Steepest rise the piece can be laid at; at least zero.
    foundation::Array<PackIdentifier> Styles;      ///< Style tags, for search and matching.
    KitCondition Condition = KitCondition::Intact; ///< State of repair.
    PackIdentifier VariantOf{};                    ///< Intact piece this one stands in for; empty when none.
    bool HasAccess = false;                        ///< Whether a character can walk through the piece.
    foundation::math::Vector3d AccessPiece{};      ///< Standing point that every walkable socket reaches.
    foundation::Array<KitSocket> Sockets;          ///< Connections.
    foundation::Array<KitPart> Parts;              ///< Meshes; at least one.
};

/// @brief One kit file, or the merged kit of a project.
struct ConstructionKit final
{
    PackIdentifier Id{};                        ///< Kit name.
    foundation::Array<KitConnector> Connectors; ///< Connector types.
    foundation::Array<KitSurface> Surfaces;     ///< Surface palette.
    foundation::Array<KitPiece> Pieces;         ///< Pieces.
};

/// @brief One placed piece of an assembly.
struct KitPlacement final
{
    PackIdentifier Id{};    ///< Placement name, unique in the assembly.
    PackIdentifier Piece{}; ///< Piece name; `Condition` may select one of its variants.
    /// Whether the placement joins `Socket` to a socket of an earlier placement. Otherwise PositionWorld and YawDegrees
    /// place it.
    bool IsAttached = false;
    PackIdentifier Socket{};                    ///< Socket of this piece that joins the target.
    PackIdentifier Target{};                    ///< Earlier placement to join.
    PackIdentifier TargetSocket{};              ///< Socket of the target.
    foundation::math::Vector3d PositionWorld{}; ///< Origin of a placement that is not attached, in metres.
    float64 YawDegrees = 0;                     ///< Rotation about +Y of a placement that is not attached.
    /// Rise per horizontal metre towards the piece's -Z end, in percent. The piece is sheared, so its walls and posts
    /// stay upright and its plan does not change.
    float64 GradePercent = 0;
    bool HasCondition = false;                     ///< Whether Condition overrides the assembly's condition.
    KitCondition Condition = KitCondition::Intact; ///< Variant to use when HasCondition.
};

/// @brief A joint that closes a loop or meets a fixed placement. Placing the pieces must bring the sockets together.
struct KitJoint final
{
    PackIdentifier First{};        ///< First placement.
    PackIdentifier FirstSocket{};  ///< Socket of the first placement.
    PackIdentifier Second{};       ///< Second placement.
    PackIdentifier SecondSocket{}; ///< Socket of the second placement.
};

/// @brief One assembly file.
struct KitAssembly final
{
    PackIdentifier Id{};                           ///< Assembly name; also its generated file name.
    content::MessageText Name{};                   ///< Display name.
    KitCondition Condition = KitCondition::Intact; ///< Variant used where a piece has one.
    foundation::Array<KitPlacement> Placements;    ///< Pieces, each after the placement it attaches to.
    foundation::Array<KitJoint> Joints;            ///< Further joints to verify.
    /// Placements a character walks through in order; consecutive ones must be joined. The first one is the start.
    foundation::Array<PackIdentifier> Route;
};

/// Elements of a column-major 3x3 linear map.
inline constexpr usize KIT_BASIS_ELEMENTS = 9;

/// @brief One placed piece after its variant was chosen.
struct KitPlacedPiece final
{
    usize Placement = 0;                        ///< Index in KitAssembly::Placements.
    usize Piece = 0;                            ///< Index in ConstructionKit::Pieces.
    float64 YawDegrees = 0;                     ///< Rotation about +Y, in [0, 360).
    float64 GradePercent = 0;                   ///< Grade towards the piece's -Z end.
    foundation::math::Vector3d PositionWorld{}; ///< Piece origin.
};

/// @brief A solved assembly.
struct KitLayout final
{
    foundation::Array<KitPlacedPiece> Pieces;           ///< One per placement, in placement order.
    foundation::Array<foundation::math::Vector3d> Walk; ///< Floor points along the route, through every joint.
};

/// Source spelling of a condition, for example "abandoned".
[[nodiscard]] std::string_view GetKitConditionName(KitCondition condition) noexcept;

/// @brief Read a kit file and check everything that needs no other file.
///
/// Checks the schema, member names, identifiers, ranges, duplicates and bounds. A piece may name a connector, surface
/// or original piece that another file of the merged kit provides.
/// @param text UTF-8 JSON, at most MAX_ENVIRONMENT_SOURCE_BYTES.
/// @param outKit Replaced on success; unchanged otherwise.
/// @param outFindings Replaced; on Rejected its findings name the property and the repair.
[[nodiscard]] PackStatus
TryReadConstructionKit(std::string_view text, ConstructionKit& outKit, PackFindings& outFindings) noexcept;

/// @brief Write a kit as canonical JSON: definitions ordered by ID, two-space indentation and a final newline.
/// @param kit Kit to write. It is not validated.
/// @param outBytes Replaced on success; unchanged on failure.
/// @return InvalidArgument for text that is not UTF-8, or AllocationFailed.
[[nodiscard]] PackStatus TryWriteConstructionKit(const ConstructionKit& kit,
                                                 foundation::Array<uint8>& outBytes) noexcept;

/// @brief Read an assembly file. Parameters match TryReadConstructionKit. Placement order is part of the source.
[[nodiscard]] PackStatus
TryReadKitAssembly(std::string_view text, KitAssembly& outAssembly, PackFindings& outFindings) noexcept;

/// @brief Write an assembly as canonical JSON. Parameters match TryWriteConstructionKit.
[[nodiscard]] PackStatus TryWriteKitAssembly(const KitAssembly& assembly, foundation::Array<uint8>& outBytes) noexcept;

/// @brief Check a merged kit: every connector, surface and original piece exists, and a variant has exactly the
/// sockets of its original, so that either one fits the same place.
/// @param kit Merged definitions of every selected kit file.
/// @param outFindings Replaced; an incompatible socket is an IncompatibleConnector finding.
[[nodiscard]] PackStatus ValidateConstructionKit(const ConstructionKit& kit, PackFindings& outFindings) noexcept;

/// @brief Place an assembly's pieces.
///
/// Chooses each piece's variant, joins attached sockets, checks grades, connectors and further joints, and follows the
/// route through access points and joints. It does not test pieces for overlap or fit terrain.
/// @param kit A kit that ValidateConstructionKit accepts.
/// @param assembly Placements and route to solve.
/// @param outLayout Replaced on success; unchanged otherwise.
/// @param outFindings Replaced; each names the placement, both sockets and the repair.
[[nodiscard]] PackStatus PlaceKitAssembly(const ConstructionKit& kit,
                                          const KitAssembly& assembly,
                                          KitLayout& outLayout,
                                          PackFindings& outFindings) noexcept;

/// @brief Shear that gives a placed piece its grade after its yaw, as a World's Renderable applies them: the basis
/// times the yaw rotation is the linear part of TransformKitPoint.
/// @param piece A piece of a KitLayout.
/// @param outBasis Nine column-major elements; the identity for a level piece.
void GetKitGradeBasis(const KitPlacedPiece& piece,
                      foundation::StaticArray<float64, KIT_BASIS_ELEMENTS>& outBasis) noexcept;

/// @brief Transform a point of a placed piece to world metres. Yaws that are multiples of 90 degrees are exact.
[[nodiscard]] foundation::math::Vector3d TransformKitPoint(const KitPlacedPiece& piece,
                                                           const foundation::math::Vector3d& pointPiece) noexcept;

/// @brief What a written World adds beside the assembly's pieces.
struct KitWorldOptions final
{
    /// Text mixed into every entity ID. Equal seeds give equal IDs, so use a fresh one to add an assembly to a World
    /// that may hold it already. Empty identifies the assembly itself.
    std::string_view IdentitySeed;
    bool HasSun = false;    ///< Add a directional light. A World without a light is black.
    bool HasPlayer = false; ///< Add a First Person Player at the start of the route.
};

/// @brief Write a placed assembly as a default World document (`ludus.world.default.v1`).
///
/// Each part becomes an entity with the canonical Renderable and, when it is solid, a Static Collider. The first part
/// of a piece carries its placement and is the parent of the others, so moving it moves the piece. The World is an
/// ordinary one afterwards: the Editor, Play and World Release need no kit support.
/// @param kit Kit that provides the meshes and materials.
/// @param assembly Assembly the layout was solved for; it names the entities.
/// @param layout Result of PlaceKitAssembly for the same kit and assembly.
/// @param options Identity seed and optional Sun and player.
/// @param outBytes Replaced on success; unchanged on failure. Equal inputs produce equal bytes.
/// @return InvalidArgument when the layout does not belong to the kit and assembly, or AllocationFailed.
[[nodiscard]] PackStatus TryWriteKitWorld(const ConstructionKit& kit,
                                          const KitAssembly& assembly,
                                          const KitLayout& layout,
                                          const KitWorldOptions& options,
                                          foundation::Array<uint8>& outBytes) noexcept;

/// @brief The merged kit and assemblies an installation wrote into a project.
struct InstalledKit final
{
    ConstructionKit Kit{};                     ///< Merged kit; without pieces when the packs provide none.
    foundation::Array<KitAssembly> Assemblies; ///< Installed assemblies, by ID.
};

/// @brief Read the kit and assemblies below a project's environment-packs directory.
/// @param projectRoot Existing project root.
/// @param outKit Replaced on success; unchanged otherwise. A project without a kit yields an empty one.
/// @param outFindings Replaced; names the file and property of each problem.
[[nodiscard]] PackStatus
ReadInstalledKit(std::string_view projectRoot, InstalledKit& outKit, PackFindings& outFindings) noexcept;
} // namespace ludus::content::environment_pack
