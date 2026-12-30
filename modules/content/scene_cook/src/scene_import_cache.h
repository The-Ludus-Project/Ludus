#pragma once

// Private local derived-data cache for scene imports.
//
// Cache entries live under `<project>/.cache/scene-imports/` (or AssetOptions::DerivedDataCacheDirectory) and store
// the cooked output (`bundle.bin`, `manifest.json`, `license.bin`, `report.json`, `objects.json`) keyed by the
// canonical source-input digests, canonical import options, importer and publisher code digests, output schema and
// target profile. Hits verify every recorded input file digest and every stored payload digest before returning.
// Runtime loading and project reopening never read or create this cache.

#include "asset_store.h"

#include <ludus/content/scene_cook/best_effort_import.h>
#include <ludus/content/scene_cook/scene_assets.h>
#include <ludus/content/scene_cook/scene_cook.h>
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/strings/string.hpp>

#include <string_view>

namespace ludus::content::scene_cook::detail
{
/// Project-relative default directory for the ignored derived-data cache.
inline constexpr std::string_view DEFAULT_IMPORT_CACHE_RELATIVE_PATH = ".cache/scene-imports";
/// Schema version of cache origin-index and entry metadata documents.
inline constexpr int64 IMPORT_CACHE_SCHEMA_VERSION = 1;
/// Schema version of the cached import output contract; bump when cached artifacts or metadata layout change.
inline constexpr int64 IMPORT_CACHE_OUTPUT_SCHEMA = 1;

/// Output of one routed scene cook (reference or best-effort), reused on cache hits.
struct CachedSceneCook final
{
    CookResult Cooked;
    /// Empty for the frozen reference profile; otherwise the profile identifier recorded in the build.
    std::string_view Profile;
    /// Raw import-report JSON for best-effort profiles; empty for reference profiles.
    Array<uint8> Report;
    /// Per-object reconciliation metadata for glTF imports; empty otherwise.
    Array<ImportedObject> Objects;
    /// Root-relative optional texture paths absent when this cook ran; if any appears, cached output is stale.
    Array<String> MissingInputs;
    /// Reference rejection message when `scene-v4.pbrt` fell back to the best-effort importer.
    String ReferenceRejection;
};

/// Resolved parameters controlling one cache lookup or store.
struct SceneImportCacheRequest final
{
    /// Project root directory (used for the default `.cache/scene-imports` location).
    std::string_view ProjectRoot;
    /// Source scene directory.
    std::string_view SourceDirectory;
    /// Resolved provenance string (`source_origin`).
    std::string_view SourceOrigin;
    /// Import options (including cache overrides, digest overrides and worker pool).
    const AssetOptions* OptionsOrNull = nullptr;
    /// Canonical glTF node keys kept as separate World entities; borrowed.
    foundation::BorrowedView<const std::string_view> SeparateNodeKeys;
    /// Target profile string describing the highest bundle version this build targets.
    std::string_view TargetProfile;
    /// Canonical manifest document of the cooked scene (populated on Store).
    const Document* ManifestOrNull = nullptr;
};

/// Callback signature matching scene_assets.cpp's source-input verifier.
using SourceInputsCheckFn = bool (*)(std::string_view source,
                                     const JsonTree& tree,
                                     JsonIndex inputs,
                                     std::string_view message,
                                     foundation::threading::JobSystem* jobsOrNull,
                                     Failure& inoutFailure) noexcept;

/// True when the derived-data cache is active for this request.
[[nodiscard]] bool IsSceneImportCacheEnabled(const AssetOptions& options) noexcept;

/// Attempt to load and fully verify a cached cook matching `request`.
/// On miss, corruption or digest mismatch, returns false without failing the import;
/// `outReport` records hits, misses and corrupt entries rejected.
[[nodiscard]] bool LookupSceneImportCache(const SceneImportCacheRequest& request,
                                          SourceInputsCheckFn verifyInputs,
                                          CachedSceneCook& outCook,
                                          SceneImportCacheReport& outReport) noexcept;

/// Persist `cooked` into the derived-data cache and enforce the byte/entry budget via LRU eviction.
/// Best-effort: storage failures and over-budget entries update `inoutReport` without failing the import.
void StoreSceneImportCache(const SceneImportCacheRequest& request,
                           const CachedSceneCook& cooked,
                           SceneImportCacheReport& inoutReport) noexcept;

/// Record a SceneImportCacheReport object inside a JSON response tree under `memberName`.
[[nodiscard]] bool AddSceneImportCacheReportJson(JsonTree& inoutTree,
                                                 JsonIndex parent,
                                                 std::string_view memberName,
                                                 const SceneImportCacheReport& report) noexcept;
} // namespace ludus::content::scene_cook::detail
