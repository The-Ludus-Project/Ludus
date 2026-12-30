#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::content::scene_cook
{
using foundation::uint64;
using foundation::usize;

/// Largest source file admitted by the cooker (bundles are bounded by scene_format::BundleLimits).
/// Also bounds each best-effort text source: pbrt includes, MTL libraries and glTF JSON.
inline constexpr usize MAX_SOURCE_BYTES = usize{64} * 1024 * 1024;
/// Largest binary scene data source read by the best-effort importers: a PLY mesh, an
/// external or base64 glTF buffer, or a whole GLB container. Encoded bytes only; decoded
/// geometry has its own budgets in the readers and the planner.
inline constexpr usize MAX_SOURCE_DATA_BYTES = usize{1024} * 1024 * 1024;
/// Largest encoded image read for a texture or environment map, including an image
/// embedded in a glTF buffer view or data URI.
inline constexpr usize MAX_SOURCE_IMAGE_BYTES = usize{256} * 1024 * 1024;
/// Inclusive source byte ceiling for the strict reference profile's entry document.
inline constexpr usize MAX_REFERENCE_DOCUMENT_BYTES = usize{1024} * 1024;
/// Inclusive source byte ceiling for the strict reference profile's license text.
inline constexpr usize MAX_LICENSE_BYTES = usize{1024} * 1024;
/// Largest single artifact in bytes; also holds the largest single-source cook
/// (scene_format::IMPORT_LIMITS.BundleBytes). Dependency closure admission is separate.
inline constexpr usize MAX_ASSET_BYTES = usize{384} * 1024 * 1024;
/// Largest logical dependency closure in encoded bytes, including material JSON,
/// scene manifests and licenses in addition to geometry/texture payloads. Each
/// selected logical resource is charged once, even when artifact files are shared.
/// This does not enlarge the assembled bundle or establish a decoded/peak-memory budget.
inline constexpr usize MAX_RESIDENT_CLOSURE_BYTES = usize{640} * 1024 * 1024;
/// Largest level or metadata document in bytes.
inline constexpr usize MAX_METADATA_BYTES = usize{1024} * 1024;
/// Largest project catalog (assets/catalog.json) in bytes. Imports record one digest
/// of their source-input map per artifact, but records of the frozen
/// reference profile and of earlier imports carry the full map (it feeds their
/// artifact keys), so such catalogs grow with resources x source files: two imports
/// of ~800-file pbrt scenes already pass 1 MiB. Matches the artifact limit rather
/// than the small-document limit.
inline constexpr usize MAX_CATALOG_BYTES = usize{64} * 1024 * 1024;
/// Default size bound of the local scene-import derived-data cache (`.cache/scene-imports`).
/// Fits several large imported scenes (such as Intel Sponza or Bistro) while bounding disk growth.
inline constexpr uint64 DEFAULT_IMPORT_CACHE_MAX_BYTES = uint64{2} * 1024 * 1024 * 1024;
/// Maximum number of content-addressed entries retained in the scene-import derived-data cache.
inline constexpr usize DEFAULT_IMPORT_CACHE_MAX_ENTRIES = 256;
/// Maximum number of origin-index records retained in the scene-import derived-data cache.
inline constexpr usize DEFAULT_IMPORT_CACHE_MAX_ORIGINS = 512;

} // namespace ludus::content::scene_cook
