#pragma once

// Landscape authoring slice LA4: portable environment packs. A pack is a directory whose environment.pack.json binds
// biome definitions, classification recipes, a biome palette, mesh LOD chains and optional climates and audio to stable
// resource IDs in the pack's own asset catalog. The manifest states dependencies, supported profiles, provenance,
// redistribution terms and attribution. A project selects packs in ludus.environment.json and may override any binding.
// Contract: docs/architecture/open-world.md#environment-packs-la4-implemented.

#include <ludus/foundation/base/core.h>

#include <ludus/content/content.h>
#include <ludus/content/procedural/biome/biome_definition.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/foundation/strings/string.hpp>

#include <string_view>

namespace ludus::content::environment_pack
{
/// Current schema version of pack manifests.
inline constexpr uint32 ENVIRONMENT_PACK_SCHEMA_VERSION = 1;
/// Current schema version of project environment sources.
inline constexpr uint32 ENVIRONMENT_PROJECT_SCHEMA_VERSION = 1;
/// Manifest of one pack, at the root of its directory.
inline constexpr std::string_view ENVIRONMENT_PACK_FILE = "environment.pack.json";
/// Index of a pack library, listing its pack directories.
inline constexpr std::string_view ENVIRONMENT_LIBRARY_FILE = "environment.packs.json";
/// Authored pack selection of a project, at the project root.
inline constexpr std::string_view ENVIRONMENT_PROJECT_FILE = "ludus.environment.json";
/// Name of the profile every current pack is qualified for; the World budget owner defines it.
inline constexpr std::string_view DEFAULT_ENVIRONMENT_PROFILE = "native-desktop-1080p60";

/// Most packs one library, resolution or preset holds.
inline constexpr usize MAX_ENVIRONMENT_PACKS = 256;
/// Largest manifest, library index or project source, in bytes.
inline constexpr usize MAX_ENVIRONMENT_SOURCE_BYTES = usize{4} * 1024 * 1024;
/// Largest credit notice text, in bytes.
inline constexpr usize MAX_PACK_NOTICE_BYTES = usize{1024} * 1024;
/// Most profiles one pack supports.
inline constexpr usize MAX_PACK_PROFILES = 16;
/// Most packs one pack or project requires directly.
inline constexpr usize MAX_PACK_REQUIREMENTS = 32;
/// Most definition or recipe files of one pack.
inline constexpr usize MAX_PACK_FILES = 256;
/// Most construction kit files of one pack or project.
inline constexpr usize MAX_PACK_KITS = 16;
/// Most kit assembly files of one pack or project, and most assemblies of one resolution.
inline constexpr usize MAX_PACK_ASSEMBLIES = 64;
/// Most LOD chains of one pack.
inline constexpr usize MAX_PACK_LOD_CHAINS = 1024;
/// Most mesh materials of one pack or project.
inline constexpr usize MAX_PACK_MATERIALS = 4096;
/// Most coarser levels of one LOD chain.
inline constexpr usize MAX_PACK_LOD_LEVELS = 8;
/// Most climates of one pack or project.
inline constexpr usize MAX_PACK_CLIMATES = 32;
/// Most audio bindings of one pack or project.
inline constexpr usize MAX_PACK_AUDIO = 128;
/// Most credits of one pack.
inline constexpr usize MAX_PACK_CREDITS = 128;
/// Most assets one credit lists.
inline constexpr usize MAX_PACK_CREDIT_COVERS = 1024;
/// Largest LOD switch distance, in metres.
inline constexpr float64 MAX_PACK_LOD_DISTANCE_METRES = 100000.0;
/// Most findings one operation reports; later findings are counted but not stored.
inline constexpr usize MAX_PACK_FINDINGS = 256;
/// Bytes of a finding's binding path.
inline constexpr usize MAX_PACK_BINDING_BYTES = 255;

/// @brief Stable lowercase identifier of a pack, credit, climate or audio binding, for example "ludus.meadow".
///
/// Uses the biome identifier rules: a letter, then letters, digits, '_', '.' or '-'.
using PackIdentifier = procedural::BiomeIdentifier;
/// Path of the offending property, for example "palette[meadow/grass]" or "dependencies[ludus.ground]".
using PackBindingPath = foundation::StaticString<MAX_PACK_BINDING_BYTES>;

/// @brief Semantic version "major.minor.patch" without prerelease or build suffixes.
struct PackVersion final
{
    uint32 Major = 0; ///< Incompatible changes.
    uint32 Minor = 0; ///< Compatible additions; incompatible while Major is zero.
    uint32 Patch = 0; ///< Compatible fixes.

    /// Versions compare equal field by field.
    [[nodiscard]] friend constexpr bool operator==(const PackVersion&, const PackVersion&) noexcept = default;
};

/// Capacity of a version text: three ten-digit fields and two dots.
inline constexpr usize MAX_PACK_VERSION_BYTES = 32;
/// Version text "major.minor.patch".
using PackVersionText = foundation::StaticString<MAX_PACK_VERSION_BYTES>;

/// Whether left orders before right.
[[nodiscard]] bool IsPackVersionLess(const PackVersion& left, const PackVersion& right) noexcept;
/// @brief Whether an available version satisfies a minimum requirement.
/// @return True when it is not older and has the same major version, and the same minor version while major is zero.
[[nodiscard]] bool DoesPackVersionSatisfy(const PackVersion& available, const PackVersion& minimum) noexcept;
/// Parse "major.minor.patch" without leading zeros; false and outVersion unchanged for any other text.
[[nodiscard]] bool TryParsePackVersion(std::string_view text, PackVersion& outVersion) noexcept;
/// Canonical text of a version.
[[nodiscard]] PackVersionText FormatPackVersion(const PackVersion& version) noexcept;

/// @brief A required pack and the oldest acceptable version.
struct PackRequirement final
{
    PackIdentifier Id{};   ///< Required pack.
    PackVersion Minimum{}; ///< Oldest version; see DoesPackVersionSatisfy.
};

/// @brief A coarser mesh used from a distance.
struct PackLodLevel final
{
    content::ResourceId Mesh{}; ///< Mesh resource.
    float64 DistanceMetres = 0; ///< Distance from which the level replaces the previous one; ascends in a chain.
};

/// @brief The coarser levels of one bound mesh. The mesh itself is level zero.
struct PackLodChain final
{
    content::ResourceId Mesh{};                                       ///< Mesh a palette binds.
    foundation::FixedArray<PackLodLevel, MAX_PACK_LOD_LEVELS> Levels; ///< One or more coarser levels.
};

/// @brief The material that draws one bound mesh. A cooked mesh names no material itself.
struct PackMeshMaterial final
{
    content::ResourceId Mesh{};     ///< Mesh a palette or LOD chain binds.
    content::ResourceId Material{}; ///< Material resource.
};

/// @brief A named climate: a cooked LUWTH file.
struct PackClimate final
{
    PackIdentifier Id{};          ///< Binding name.
    content::ResourcePath Path{}; ///< LUWTH file relative to the pack or project root.
};

/// @brief A named sound or music cue.
struct PackAudio final
{
    PackIdentifier Id{};            ///< Binding name.
    content::ResourceId Resource{}; ///< Sound or music ID in content/catalog.json of the pack or project.
};

/// @brief Whether a credited asset may ship in a packaged game.
enum class PackRedistribution : uint8
{
    Permitted,  ///< "permitted": may ship; attribution is still listed.
    WithNotice, ///< "with_notice": may ship together with its notice text.
    Restricted, ///< "restricted": may be used while authoring but not shipped; packaging fails.
};

/// @brief Provenance, terms and attribution of a set of pack assets.
struct PackCredit final
{
    PackIdentifier Id{};                ///< Credit name, unique within the pack.
    content::MessageText Title{};       ///< Work title.
    content::MessageText Attribution{}; ///< Authors or rights holder, as they ask to be credited.
    content::MessageText Source{};      ///< Where the work came from: a URL or a description of the original.
    content::MessageText License{};     ///< Licence name, preferably an SPDX identifier.
    content::ResourcePath Notice{};     ///< Licence or notice text relative to the pack root; empty when none.
    PackRedistribution Redistribution = PackRedistribution::Restricted; ///< Terms for shipping.
    /// Covered assets: resource IDs of either catalog, or "climate/<id>". Exactly one credit of a pack is empty; it
    /// covers the pack's authored data and every asset that no other credit lists.
    foundation::Array<content::ResourceId> Covers;
};

/// @brief One pack manifest. Paths are relative to the pack root.
struct EnvironmentPackManifest final
{
    PackIdentifier Id{};                                  ///< Stable pack identity.
    PackVersion Version{};                                ///< Pack version.
    content::MessageText Name{};                          ///< Display name; never used for identity.
    foundation::Array<PackIdentifier> Profiles;           ///< Supported target profiles; at least one.
    foundation::Array<PackRequirement> Dependencies;      ///< Packs whose biomes or assets this pack uses.
    foundation::Array<content::ResourcePath> Definitions; ///< Biome definition sources (.biome.json).
    foundation::Array<content::ResourcePath> Recipes;     ///< Classification recipes (.biomerecipe.json).
    content::ResourcePath Palette{};                      ///< Biome palette (.biomepalette.json); empty when none.
    foundation::Array<PackLodChain> Lods;                 ///< LOD chains of bound meshes.
    foundation::Array<PackMeshMaterial> Materials;        ///< Materials of bound meshes and LOD levels.
    foundation::Array<PackClimate> Climates;              ///< Optional climates.
    foundation::Array<PackAudio> Audio;                   ///< Optional sound and music bindings.
    foundation::Array<content::ResourcePath> Kits;        ///< Construction kits (.kit.json); see construction_kit.h.
    foundation::Array<content::ResourcePath> Assemblies;  ///< Example assemblies (.kitassembly.json).
    foundation::Array<PackCredit> Credits;                ///< Provenance and terms of everything in the pack.
};

/// One exact release in a preset, including dependencies that the project does not directly select.
struct EnvironmentPackPin final
{
    PackIdentifier Id{};          ///< Stable pack ID.
    PackVersion Version{};        ///< Required release, independent of the declared minimum.
    content::Digest PackDigest{}; ///< Digest of the release as computed by ResolveEnvironment.
};

/// @brief A project's authored pack selection and overrides. Paths are relative to the project root.
struct EnvironmentProject final
{
    /// Exact closure of a shared preset. Empty for an ordinary selection or while previewing new versions.
    foundation::Array<EnvironmentPackPin> Pins;
    /// Optional customized classification recipe JSON. Replaces the selected pack recipe with the same ID.
    foundation::String RecipeSource{};
    /// Seed for generation from RecipeSource. Classification itself is deterministic and draws no random numbers.
    uint64 Seed = 0;
    /// Portable palette overrides in biome palette JSON. A local Palette takes precedence per slot.
    foundation::String PaletteSource{};
    PackIdentifier Profile{};                 ///< Target profile every selected pack must support.
    foundation::Array<PackRequirement> Packs; ///< Selected packs; their dependencies resolve automatically.
    /// Optional .biomepalette.json whose bindings replace pack bindings of the same (biome, slot) with resources from
    /// the project's own catalog.
    content::ResourcePath Palette{};
    /// Materials that replace a pack's material of the same bound mesh, or give one to a project mesh.
    foundation::Array<PackMeshMaterial> Materials;
    foundation::Array<PackClimate> Climates; ///< Climates that replace pack climates of the same ID, or add one.
    foundation::Array<PackAudio> Audio;      ///< Cues that replace pack audio of the same ID, or add one.
    /// Kits whose surfaces and pieces replace pack ones of the same ID, or add some. A replacement piece must keep
    /// every socket. Meshes and materials come from the selected packs or the project's own catalog.
    foundation::Array<content::ResourcePath> Kits;
    foundation::Array<content::ResourcePath>
        Assemblies; ///< Assemblies that replace pack ones of the same ID, or add some.
};

/// @brief Status of environment pack operations.
enum class PackStatus : uint8
{
    Success,          ///< Completed; the findings hold only warnings.
    InvalidArgument,  ///< A view or argument violates its contract; outputs unchanged.
    Rejected,         ///< At least one finding blocks the operation; outputs and the project are unchanged.
    AllocationFailed, ///< Storage could not be allocated; outputs and the project are unchanged.
};

/// @brief What a finding reports.
enum class PackFindingCode : uint8
{
    MalformedSource,          ///< A source is unreadable, not valid JSON or does not match its schema.
    UnsupportedSchema,        ///< A source schema is newer than this build or unknown.
    InvalidValue,             ///< A value lies outside its documented range.
    DuplicateIdentifier,      ///< Two packs, definitions, bindings or credits use the same identity.
    MissingPack,              ///< No library holds a required pack.
    VersionConflict,          ///< No available version satisfies every requirement.
    UnsupportedProfile,       ///< A pack does not support the project's profile.
    MissingReference,         ///< A binding, file, resource or dependency names nothing.
    IncompatibleAsset,        ///< A bound resource has a kind the binding does not accept.
    IncompatibleConnector,    ///< Two kit sockets do not fit, or a stand-in piece changes a socket.
    CorruptAsset,             ///< A stored artifact is missing or fails its digest.
    ProjectConflict,          ///< The project holds different content where the pack would install.
    RedistributionRestricted, ///< Warning: a bound asset may not ship; packaging the game fails.
    StorageFailure,           ///< Reading or writing failed.
};

/// @brief One finding with the exact binding and the next step.
struct PackFinding final
{
    PackFindingCode Code = PackFindingCode::MalformedSource; ///< What was found.
    bool IsBlocking = true;                                  ///< Whether the operation was rejected because of it.
    PackIdentifier Pack{};          ///< Pack that owns the binding; empty for the project or a library.
    PackBindingPath Binding{};      ///< Offending binding or property.
    content::MessageText Message{}; ///< What is wrong, with the inputs involved.
    content::MessageText Repair{};  ///< One sentence naming the change that resolves the finding.
};

/// @brief Bounded findings in resolution order, which does not depend on library or directory order.
struct PackFindings final
{
    foundation::Array<PackFinding> Items; ///< At most MAX_PACK_FINDINGS findings.
    usize OmittedCount = 0;               ///< Findings beyond the bound.

    /// Whether any finding blocks the operation.
    [[nodiscard]] bool HasBlocking() const noexcept;
};

/// Stable name of a finding code, for example "UnsupportedProfile".
[[nodiscard]] std::string_view GetPackFindingCodeName(PackFindingCode code) noexcept;
/// Source spelling of redistribution terms, for example "with_notice".
[[nodiscard]] std::string_view GetPackRedistributionName(PackRedistribution terms) noexcept;

/// @brief Read a pack manifest and check everything that needs no other file.
///
/// Checks the schema, member names, identifiers, versions, ranges, path safety, duplicates and the default credit.
/// @param text UTF-8 JSON, at most MAX_ENVIRONMENT_SOURCE_BYTES.
/// @param outManifest Replaced on success; unchanged otherwise.
/// @param outFindings Replaced; on Rejected its findings name the property and the repair.
[[nodiscard]] PackStatus
TryReadEnvironmentPack(std::string_view text, EnvironmentPackManifest& outManifest, PackFindings& outFindings) noexcept;

/// @brief Read a project's ludus.environment.json text. Parameters match TryReadEnvironmentPack.
[[nodiscard]] PackStatus
TryReadEnvironmentProject(std::string_view text, EnvironmentProject& outProject, PackFindings& outFindings) noexcept;

/// @brief Write a project source as canonical JSON: sets ordered by ID, two-space indentation and a final newline.
/// @param project Any project with valid identifiers and paths.
/// @param outBytes Replaced on success; unchanged on failure.
/// @return InvalidArgument for invalid UTF-8 or output larger than MAX_ENVIRONMENT_SOURCE_BYTES.
/// Returns AllocationFailed when storage is unavailable.
[[nodiscard]] PackStatus TryWriteEnvironmentProject(const EnvironmentProject& project,
                                                    foundation::Array<uint8>& outBytes) noexcept;
} // namespace ludus::content::environment_pack
