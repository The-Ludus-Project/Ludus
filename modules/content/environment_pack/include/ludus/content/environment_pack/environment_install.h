#pragma once

// Resolve a project's environment packs offline and install the result. Resolution reads the pack libraries and the
// project, never the network, and writes nothing. Installation publishes the resolved asset closure and a generated
// environment-packs/ directory as one recoverable change.
// Contract: docs/architecture/open-world.md#environment-packs-la4-implemented.

#include <ludus/foundation/base/core.h>

#include <ludus/content/content.h>
#include <ludus/content/environment_pack/environment_pack.h>
#include <ludus/content/scene_cook/asset_publication.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/strings/string.hpp>

#include <string_view>

namespace ludus::content::environment_pack
{
/// Generated directory of the resolved environment, below the project root. Commit it with the project.
inline constexpr std::string_view ENVIRONMENT_DIRECTORY = "environment-packs";
/// Lock file in the generated directory: exact versions, bindings, resource closure, credits and file digests.
inline constexpr std::string_view ENVIRONMENT_LOCK_FILE = "environment.lock.json";
/// Resolved palette in the generated directory, with project overrides applied.
inline constexpr std::string_view ENVIRONMENT_PALETTE_FILE = "environment.biomepalette.json";
/// Attribution text in the generated directory; packaging copies its folder into the game.
inline constexpr std::string_view ENVIRONMENT_CREDITS_FILE = "credits/CREDITS.txt";
/// Schema version of the lock file.
inline constexpr uint32 ENVIRONMENT_LOCK_SCHEMA_VERSION = 1;
/// Most libraries one search uses.
inline constexpr usize MAX_ENVIRONMENT_LIBRARIES = 16;

/// @brief One pack found in a library.
struct EnvironmentPackEntry final
{
    foundation::String Root;            ///< Pack directory.
    EnvironmentPackManifest Manifest{}; ///< Validated manifest.
    content::Digest ManifestDigest{};   ///< SHA-256 of the manifest bytes.
};

/// @brief Packs available to a resolution, ordered by ID and version.
struct EnvironmentPackLibrary final
{
    foundation::Array<EnvironmentPackEntry> Packs; ///< At most MAX_ENVIRONMENT_PACKS entries.
};

/// @brief Read the pack libraries' indexes and manifests.
///
/// A library is a directory whose environment.packs.json lists its pack directories, so a copy or relocated SDK
/// resolves identically on every host. The same pack version may appear in several libraries when its manifest bytes
/// are equal; the first is used.
/// @param libraryRoots Library directories in search order; at most MAX_ENVIRONMENT_LIBRARIES.
/// @param outLibrary Replaced on success; unchanged otherwise.
/// @param outFindings Replaced; names the library, pack directory or manifest property of each problem.
[[nodiscard]] PackStatus LoadEnvironmentPackLibrary(foundation::BorrowedView<const std::string_view> libraryRoots,
                                                    EnvironmentPackLibrary& outLibrary,
                                                    PackFindings& outFindings) noexcept;

/// @brief One selected pack and the part of its asset closure that the project's bindings reach.
struct ResolvedEnvironmentPack final
{
    PackIdentifier Id{};          ///< Pack identity.
    PackVersion Version{};        ///< Selected version.
    foundation::String Root;      ///< Pack directory the resolution read.
    content::Digest PackDigest{}; ///< Digest of the manifest, every file it names and both catalogs.
    foundation::Array<scene_cook::AssetClosureRecord> Resources; ///< Reachable resources, by ID.
};

/// @brief One file to install, with its whole contents.
struct EnvironmentOutputFile final
{
    content::ResourcePath Path{};   ///< Path relative to the generated directory or the project's content folder.
    foundation::Array<uint8> Bytes; ///< Contents.
};

/// @brief One audio catalog entry an installation adds.
struct EnvironmentAudioResource final
{
    content::Resource Resource{};   ///< Catalog entry with its installed path.
    foundation::Array<uint8> Bytes; ///< Contents.
};

/// @brief A complete resolution: everything an installation writes, independent of absolute paths.
struct EnvironmentResolution final
{
    foundation::Array<ResolvedEnvironmentPack> Packs; ///< Selected packs, by ID.
    /// Generated directory contents, by path, including the lock. Equal inputs produce equal bytes on every host.
    foundation::Array<EnvironmentOutputFile> Files;
    foundation::Array<EnvironmentAudioResource> Audio; ///< Audio closure to add to content/catalog.json.
    content::Digest LockDigest{};                      ///< SHA-256 of the lock bytes; identifies the resolution.
};

/// How to choose between compatible releases when a project has no exact pin.
enum class EnvironmentVersionPreference : uint8
{
    Oldest, ///< Stable default for normal resolution and installation.
    Newest, ///< Preview the newest available compatible release of each dependency.
};

/// @brief Resolve a project against a library without writing.
///
/// Honors exact pins and declared requirements, checks profiles, merges definitions, recipes and
/// palettes, applies the project's overrides and verifies every reachable artifact, climate and cue.
/// @param projectRoot Existing project root; its own catalogs are read only for overrides.
/// @param project The project's selection.
/// @param preference Order for unpinned versions. A preset pin must match both version and digest.
/// @param library Packs from LoadEnvironmentPackLibrary.
/// @param outResolution Replaced on success; unchanged otherwise.
/// @param outFindings Replaced; warnings on success, and every blocking binding with its repair on Rejected.
[[nodiscard]] PackStatus
ResolveEnvironment(std::string_view projectRoot,
                   const EnvironmentProject& project,
                   const EnvironmentPackLibrary& library,
                   EnvironmentResolution& outResolution,
                   PackFindings& outFindings,
                   EnvironmentVersionPreference preference = EnvironmentVersionPreference::Oldest) noexcept;

/// @brief Update exact pins after a deliberate change to a preset's direct pack requirements.
/// Retains surviving versions and digests, removes unreachable pins and pins new dependencies. Call only for an
/// explicit selection edit. ResolveEnvironment still verifies all digests before installation or sharing.
/// @param library Available releases.
/// @param inoutProject Selection with edited Packs. Pins change only on success. Unpinned selections stay unpinned.
/// @param outFindings Replaced with selection or content diagnostics.
/// @return Success when the edit can be represented, otherwise the selection or allocation failure.
[[nodiscard]] PackStatus ReconcileEnvironmentPins(const EnvironmentPackLibrary& library,
                                                  EnvironmentProject& inoutProject,
                                                  PackFindings& outFindings) noexcept;

/// @brief A project's pack selection together with the file state it was read from.
struct EnvironmentProjectSource final
{
    EnvironmentProject Project{};   ///< The selection; edit it to change the project's packs.
    content::Digest SourceDigest{}; ///< SHA-256 of ludus.environment.json as read; meaningful when HasFile.
    bool HasFile = false;           ///< Whether the project had the file.
};

/// @brief Read a project's ludus.environment.json.
/// @param projectRoot Existing project root.
/// @param outSource Replaced on success; unchanged otherwise. A project without the file yields a source without packs
/// and with DEFAULT_ENVIRONMENT_PROFILE, so a first selection can be edited into it.
/// @param outFindings Replaced; names the property and the repair of each problem.
[[nodiscard]] PackStatus ReadEnvironmentProjectSource(std::string_view projectRoot,
                                                      EnvironmentProjectSource& outSource,
                                                      PackFindings& outFindings) noexcept;

/// @brief Whether an installation only checks or also writes.
enum class EnvironmentInstallMode : uint8
{
    Check,   ///< Compare with the project and report conflicts; write nothing.
    Publish, ///< Check, then publish.
};

/// @brief Install a resolution into a project.
///
/// Rejects the change before writing when the project's catalog holds a different resource under a pack's ID, a
/// generated file was edited, or environment-packs/ holds other files. Updating replaces only content that the previous
/// installation recorded in its lock; project resources and authored sources are never changed.
/// @param projectRoot Existing project root.
/// @param resolution Result of ResolveEnvironment for this project.
/// @param editedSourceOrNull An edited selection to write to ludus.environment.json in the same change; the file must
/// still match the state it was read from. Null leaves the file as it is.
/// @param mode Whether to write.
/// @param outFindings Replaced; empty on Success.
[[nodiscard]] PackStatus InstallEnvironment(std::string_view projectRoot,
                                            const EnvironmentResolution& resolution,
                                            const EnvironmentProjectSource* editedSourceOrNull,
                                            EnvironmentInstallMode mode,
                                            PackFindings& outFindings) noexcept;
} // namespace ludus::content::environment_pack
