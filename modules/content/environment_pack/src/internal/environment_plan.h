#pragma once

// The merged environment between resolution and output: effective bindings with their owners, and the text and lock
// documents generated from them.

#include "pack_contents.h"

#include <ludus/content/environment_pack/environment_install.h>
#include <ludus/content/procedural/biome/biome_classification.h>
#include <ludus/content/procedural/biome/biome_definition.h>
#include <ludus/foundation/containers/array.hpp>

namespace ludus::content::environment_pack
{
/// Owner index of the project; packs use their index in EnvironmentPlan::Packs.
inline constexpr usize PROJECT_OWNER = ~usize{0};

/// One resource of a binding and the store that supplies it.
struct BoundAsset final
{
    content::ResourceId Resource{};
    uint32 Weight = 1;
    float64 DistanceMetres = 0; ///< Switch distance of a LOD level; zero for every other asset.
    usize Owner = PROJECT_OWNER;
};

/// One effective binding after project overrides: a palette slot such as "palette[meadow/grass]", the LOD levels or the
/// material of a bound mesh ("lods[mesh/id]", "materials[mesh/id]"), a climate or an audio cue.
struct EnvironmentBinding final
{
    PackBindingPath Name{};
    usize Provider = PROJECT_OWNER;       ///< Who states the binding.
    foundation::Array<BoundAsset> Assets; ///< Catalog resources; empty for a climate.
};

/// A restricted credit and one binding that depends on it.
struct RestrictedBinding final
{
    usize Pack = 0;
    usize Credit = 0;
    PackBindingPath Binding{};
};

/// Everything the generated files state.
struct EnvironmentPlan final
{
    PackIdentifier Profile{};
    PackIdentifier Recipe{};
    uint64 Seed = 0;
    foundation::Array<PackContents> Packs;                                         ///< By pack ID.
    foundation::Array<foundation::Array<scene_cook::AssetClosureRecord>> Closures; ///< Reachable resources, per pack.
    foundation::Array<EnvironmentBinding> Bindings;                                ///< By name.
    foundation::Array<EnvironmentAudioResource> Audio;                             ///< In pack and binding order.
    foundation::Array<usize> AudioOwners;                                          ///< Pack of each audio resource.
    foundation::Array<RestrictedBinding> Restricted;                               ///< Bindings that may not ship.
};

/// Whether a credit covers anything the plan installs. The default credit always does, because it covers the pack's
/// authored data.
[[nodiscard]] bool IsCreditUsed(const EnvironmentPlan& plan, usize pack, const PackCredit& credit) noexcept;
/// The credit of one of a pack's assets: the one that lists it, or the default credit.
[[nodiscard]] usize FindCredit(const EnvironmentPackManifest& manifest, std::string_view asset) noexcept;
/// Path of a credit's notice in the generated directory.
void SetNoticePath(content::ResourcePath& outPath, const PackIdentifier& pack, const PackIdentifier& credit) noexcept;

/// Add the attribution text and used notices to the output files.
[[nodiscard]] bool AddCreditFiles(const EnvironmentPlan& plan,
                                  foundation::Array<EnvironmentOutputFile>& inoutFiles) noexcept;
/// Write the lock of a plan and its generated files, which must be in path order and exclude the lock.
[[nodiscard]] PackStatus WriteLock(const EnvironmentPlan& plan,
                                   const foundation::Array<EnvironmentOutputFile>& files,
                                   foundation::Array<uint8>& outBytes) noexcept;

/// One installed audio resource a lock records.
struct LockedAudio final
{
    content::ResourceId Resource{};
    content::ResourcePath Path{}; ///< Relative to the project's content folder.
    content::Digest ContentDigest{};
};

/// One generated file a lock records.
struct LockedFile final
{
    content::ResourcePath Path{};
    content::Digest ContentDigest{};
};

/// The parts of a lock an update needs.
struct EnvironmentLock final
{
    foundation::Array<scene_cook::AssetClosureRecord> Resources;
    foundation::Array<LockedAudio> Audio;
    foundation::Array<LockedFile> Files;
};

/// Read a lock written by WriteLock.
[[nodiscard]] bool ReadLock(std::string_view text, EnvironmentLock& outLock, FindingCollector& inoutFindings) noexcept;
} // namespace ludus::content::environment_pack
