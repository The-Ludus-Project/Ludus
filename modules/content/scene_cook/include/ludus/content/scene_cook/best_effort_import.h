#pragma once

#include <ludus/content/content.h>
#include <ludus/content/scene_cook/scene_cook.h>
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/strings/string.hpp>

#include <span>
#include <string_view>

/// @file
/// Best-effort scene importers: pbrt-v4 (profile pbrt-best-effort-v1), glTF 2.0
/// and GLB (gltf-best-effort-v1) and Wavefront OBJ with MTL (obj-best-effort-v1),
/// and the importers of Ludus's own scene source format (ludus-scene-v1) and of
/// voxel assets (voxel-chunk-mesh-v1), which share their planner and report.
///
/// Unlike the frozen pbrt-reference-v1 staircase2 cooker, these importers accept
/// general scenes with reported approximations: unsupported features become
/// documented fallbacks, and the scene is fitted to the LUSCN limits in
/// Ludus::SceneFormat's import profile (256 meshes/materials/textures, 1024
/// objects, 256 MiB texels and 384 MiB encoded bundle). Complete geometry is
/// retained or rejected against the byte budget. Version 7 retains linear
/// base-color factors independently of decoded textures; constant swatches
/// already include their factor. Every compromise is recorded in a deterministic, versioned
/// JSON import report. Authored pbrt lighting that cannot fit without losing
/// sources or energy rejects explicitly; decorative glTF/OBJ emission is dropped
/// with a diagnostic instead. All front-ends share one format-neutral
/// intermediate representation and budget planner. See
/// docs/development/best-effort-scene-import.md.
namespace ludus::foundation::threading
{
class JobSystem;
} // namespace ludus::foundation::threading

namespace ludus::content::scene_cook
{
/// Profile identifier of the pbrt-v4 importer, recorded in the import report and the catalog.
inline constexpr std::string_view BEST_EFFORT_PROFILE = "pbrt-best-effort-v1";
/// Profile identifier of the glTF 2.0 / GLB importer.
inline constexpr std::string_view GLTF_BEST_EFFORT_PROFILE = "gltf-best-effort-v1";
/// Profile identifier of the Wavefront OBJ/MTL importer.
inline constexpr std::string_view OBJ_BEST_EFFORT_PROFILE = "obj-best-effort-v1";
/// Profile identifier of the Ludus scene source (.luscene.json) importer.
inline constexpr std::string_view LUDUS_SCENE_PROFILE = "ludus-scene-v1";
/// Profile identifier of the voxel importer (MagicaVoxel .vox and voxel source .luvox.json).
inline constexpr std::string_view VOXEL_CHUNK_MESH_PROFILE = "voxel-chunk-mesh-v1";
/// Cell edge length, in micrometres, that ImportVoxelAsset gives MagicaVoxel files, which carry no scale: 0.1 m.
inline constexpr uint32 DEFAULT_MAGICA_VOXEL_CELL_SIZE_MICROMETRES = 100000;

/// @brief Scene source container recognised by DetectSceneSourceFormat.
enum class SceneSourceFormat : uint8
{
    /// Not recognised.
    Unknown,
    /// pbrt-v4 scene description text.
    Pbrt,
    /// glTF 2.0 JSON (.gltf) or binary container (.glb).
    Gltf,
    /// Wavefront OBJ text.
    Obj,
    /// Ludus scene source JSON (.luscene.json); see Ludus::SceneSource.
    LudusScene,
    /// Voxel asset: a MagicaVoxel file (.vox) or a voxel source (.luvox.json); see Ludus::ContentVoxel.
    Voxel,
};
/// Version of the glTF node metadata vocabulary: the `ludus_` properties of a node's `extras` object.
inline constexpr uint32 SOURCE_METADATA_VERSION = 1;
/// Longest ImportedObject::Key in bytes. A longer source path is recorded as its SHA-256.
inline constexpr usize MAX_SOURCE_KEY_BYTES = 200;

/// @brief World component that source node metadata can declare. Values are bits of ImportedObject::Components.
enum class SourceComponent : uint8
{
    /// Solid triangles for Explore as Player and Play.
    StaticCollider = 1,
    /// Kept loaded everywhere instead of placed in World cells.
    AlwaysLoaded = 2,
};
/// @brief Spellings of one SourceComponent.
struct SourceComponentDefinition final
{
    /// Component bit.
    SourceComponent Component = SourceComponent::StaticCollider;
    /// Boolean property of a glTF node's `extras` that declares the component.
    std::string_view Property;
    /// Name recorded in reports, import plans and level objects.
    std::string_view Name;
};
/// Number of SourceComponent values.
inline constexpr usize SOURCE_COMPONENT_COUNT = 2;
/// Every component the metadata vocabulary declares, in recorded order.
inline constexpr foundation::StaticArray<SourceComponentDefinition, SOURCE_COMPONENT_COUNT> SOURCE_COMPONENTS{
    SourceComponentDefinition{SourceComponent::StaticCollider, "ludus_static_collider", "static_collider"},
    SourceComponentDefinition{SourceComponent::AlwaysLoaded, "ludus_always_loaded", "always_loaded"},
};

/// Version of the import report JSON schema.
inline constexpr uint32 IMPORT_REPORT_SCHEMA = 1;

/// @brief Options for the best-effort importers.
struct BestEffortOptions final
{
    /// Parse and plan only: no image decoding, except for ShouldSeparateSun, and no bundle. The report is
    /// complete except for texture sizes, and BestEffortResult::Bundle stays empty.
    bool IsDryRun = false;
    /// Optional caller-owned job system on which texture images are decoded in parallel;
    /// nullptr decodes them one at a time on the calling thread.
    ///
    /// The importer reads every image file on the calling thread, then decodes batches of
    /// up to min(GetWorkerCount() + 1, 8) images in jobs while the caller helps in Wait,
    /// so it holds at most that many extra decoded images. Bundles, reports and input
    /// digests are byte-identical for every worker count, including zero and nullptr.
    /// The system must be initialized, must have no graph in flight for the duration of
    /// the import (a busy system makes the import decode serially), and is used from the
    /// calling thread only. Browser builds pass a zero-worker system or nullptr. Not owned.
    foundation::threading::JobSystem* JobsOrNull = nullptr;
    /// Optional latitude/longitude lighting image relative to the scene source directory.
    /// Empty preserves source lighting. An existing authored environment rejects this
    /// addition; analytic lights and emission are retained. The image must resolve
    /// inside the source root, including symlinks, and participates in source digests.
    /// The caller keeps this borrowed view alive for the duration of the call.
    /// Linear HDR energy is retained with a bounded texture and radiance multiplier;
    /// +Y is north, longitude zero is +X, increasing longitude turns toward +Z.
    std::string_view EnvironmentFile;
    /// Separate a dominant compact peak of the HDR environment, chosen or authored, into an enabled directional
    /// light: its direction is the radiance-weighted centroid of the removed texels, its RGB illuminance their
    /// radiance integral and its angular radius that of their solid angle. The texels take the surrounding sky, so
    /// the light plus the residual environment keep the original energy. An environment without such a peak, or
    /// whose capture clipped the sun, stays unchanged and the report gives the reason. A dry run then decodes the
    /// environment so that its report shows the result.
    bool ShouldSeparateSun = false;
    /// Leave Ludus scene source `aperture` objects out of the bundle, each with an
    /// APERTURE_DEFERRED note in the report, for a caller that generates them itself:
    /// the editor turns them into World aperture entities whose opening stays editable.
    /// False (the default) cooks them as their screen polygons like any other object.
    /// Other source formats ignore it. A scene whose every object is deferred has no
    /// drawable shapes and fails the import.
    bool ShouldDeferApertures = false;
    /// ImportedObject::Key values of glTF nodes that already have their own World entity. Such a node keeps
    /// its own object after its last `ludus_` property is removed. Other source formats ignore it.
    /// The caller keeps the borrowed views alive for the duration of the call.
    foundation::BorrowedView<const std::string_view> SeparateNodeKeys;
};

/// @brief Source identity and declared World components of one cooked object, for matching a reimport to the
/// World entities of an earlier import.
struct ImportedObject final
{
    /// Identity across imports of one source, at most MAX_SOURCE_KEY_BYTES: `node:<path>` or `id:<ludus_id>` for a
    /// glTF node with its own object, `material:<name>` for the nodes merged by material. Unique in one import.
    foundation::String Key;
    /// `node:<path>` of a node identified by `ludus_id`, so an entity imported before the property was added still
    /// matches; empty otherwise.
    foundation::String PathKey;
    /// Display name: the node's or the source material's; empty when the source has no usable name.
    foundation::String Name;
    /// Key of the merged object that the object's material would give, whether or not this import has one.
    foundation::String MaterialKey;
    /// Name, one-based index and emitter identity that the cooked material record carries.
    foundation::String MaterialName;
    /// See MaterialName; zero for the default material.
    uint32 MaterialIdentity = 0;
    /// See MaterialName; zero for a non-emitter.
    foundation::core::uint64 EmitterIdentity = 0;
    /// SourceComponent bits the node declares.
    uint32 Components = 0;
    /// SourceComponent bits whose property could not be read; a reimport leaves these components as they are.
    uint32 UnreadComponents = 0;
};

/// @brief Headline numbers of one import, also present in the report.
struct ImportSummary final
{
    /// Text source files read (the entry file plus pbrt includes or MTL libraries).
    uint32 SourceFiles = 0;
    /// Shape placements after instance expansion.
    uint32 SourcePlacements = 0;
    /// Vertex records across all placements before exact compaction and budgeting;
    /// counts above the uint32 range saturate at its maximum.
    uint32 SourceVertices = 0;
    /// Triangle indices across all placements before budgeting (three per triangle);
    /// counts above the uint32 range saturate at its maximum.
    uint32 SourceIndices = 0;
    /// Materials defined by the source (named and anonymous Material directives).
    uint32 SourceMaterials = 0;
    /// Image and spectrum textures defined by the source.
    uint32 SourceTextures = 0;
    /// pbrt AreaLightSource directives (each makes the shapes after it in its block
    /// emissive), or emissive glTF/MTL materials in use.
    uint32 SourceAreaLights = 0;
    /// Meshes in the cooked bundle: one per material slot, and one per material of each glTF node with its own object.
    uint32 CookedMeshes = 0;
    /// Materials in the cooked bundle.
    uint32 CookedMaterials = 0;
    /// Textures in the cooked bundle, swatches included.
    uint32 CookedTextures = 0;
    /// Objects in the cooked bundle.
    uint32 CookedObjects = 0;
    /// Vertices across all cooked meshes.
    uint32 CookedVertices = 0;
    /// Triangle indices across all cooked meshes (three per retained triangle).
    uint32 CookedIndices = 0;
    /// Placements omitted from the cooked scene. Geometry budgeting never drops
    /// placements: a scene that cannot fit the bundle byte budget fails the import.
    uint32 DroppedPlacements = 0;
    /// Bundle size in bytes (zero for a dry run).
    usize BundleBytes = 0;
    /// Warning-level diagnostics (occurrences).
    uint32 Warnings = 0;
    /// Error-level diagnostics (occurrences); nonzero means the import failed.
    uint32 Errors = 0;
};

/// @brief Outputs of the best-effort importers.
struct BestEffortResult final
{
    /// LUSCN version 3 bundle with authored photometric lighting and triangle bake coordinates (scene.luscn); empty for
    /// a dry run.
    foundation::Array<uint8> Bundle;
    /// Import report JSON (import-report.json) including its trailing newline.
    foundation::Array<uint8> Report;
    /// Source format that produced the result; Unknown before an import ran.
    SceneSourceFormat Format = SceneSourceFormat::Unknown;
    /// Importer profile identifier (one of the *_PROFILE constants); empty before an import ran.
    std::string_view Profile;
    /// Verbatim LICENSE.txt (or LICENSE.md) from the import root; empty when absent.
    foundation::Array<uint8> License;
    /// Creator credit embedded in the source (glTF `asset.copyright`), as authored; empty when absent. It names the
    /// creator and does not replace License.
    foundation::String Copyright;
    /// Headline numbers.
    ImportSummary Summary;
    /// Root-relative paths of every file the import read (text sources, PLY or glTF buffer files,
    /// referenced images and the licence), without duplicates, in first-use order.
    /// Callers re-hash these to detect a source that changed after the import.
    foundation::Array<foundation::String> Inputs;
    /// SHA-256 of the exact bytes the import consumed from each Inputs entry (parallel array).
    foundation::Array<Digest> InputDigests;
    /// Root-relative paths of referenced texture files that were not found on disk during import,
    /// without duplicates, in first-use order. Callers invalidate cached outputs if any appears.
    foundation::Array<foundation::String> MissingInputs;
    /// One entry per cooked object in bundle order, also after a dry run. Only the glTF importer fills it.
    foundation::Array<ImportedObject> Objects;
};

/// Import a pbrt-v4 entry file with the best-effort profile.
/// @param entryFile Native path of the .pbrt file. Its directory is the import root;
/// Include/Import, PLY and image paths must resolve inside it.
/// @param options Dry-run selection, companion environment and decoder job system.
/// @param outResult Replaced on success. On a parse failure with diagnostics,
/// outResult.Report still holds the report so the caller can show why.
/// @param outError Set on failure: Invalid (syntax errors or nothing drawable),
/// NotFound/IoError (entry file), Cancelled, OutOfMemory.
/// @param cancelOrNull Optional cancellation hook polled per directive and per placement.
/// @return true on success.
/// @note Synchronous file I/O on Linux and macOS; other targets report Unsupported
/// until the browser source file system lands. Deterministic: equal inputs give equal bytes.
[[nodiscard]] bool ImportPbrtBestEffort(std::string_view entryFile,
                                        const BestEffortOptions& options,
                                        BestEffortResult& outResult,
                                        CookError& outError,
                                        const Cancellation* cancelOrNull = nullptr) noexcept;

/// Import a glTF 2.0 (.gltf) or GLB (.glb) entry file with the best-effort profile.
/// The static triangle-mesh subset (node hierarchy, instancing, core metallic-roughness
/// materials, perspective cameras, KHR_lights_punctual) is read; unsupported content
/// is reported. A file that requires an unsupported extension fails with Invalid.
/// @param entryFile Native path of the entry file. Its directory is the import root;
/// external buffers and images must resolve inside it. Data URIs are decoded in memory.
/// @param options Dry-run selection, companion environment and decoder job system.
/// @param outResult Replaced. On a failure with diagnostics, outResult.Report still holds
/// the report so the caller can show why.
/// @param outError Set on failure: Invalid (malformed input, unsupported required
/// features or nothing drawable), NotFound/IoError (entry file), Cancelled, OutOfMemory.
/// @param cancelOrNull Optional cancellation hook polled per node, primitive and placement.
/// @return true on success.
/// @note Same platform and determinism contract as ImportPbrtBestEffort.
[[nodiscard]] bool ImportGltfBestEffort(std::string_view entryFile,
                                        const BestEffortOptions& options,
                                        BestEffortResult& outResult,
                                        CookError& outError,
                                        const Cancellation* cancelOrNull = nullptr) noexcept;

/// Import a Wavefront OBJ entry file and the MTL libraries it names.
/// Faces are fan-triangulated (at most 64 corners), Phong-style materials are mapped to
/// metallic-roughness with the documented conversion, and the result is fitted to LUSCN.
/// @param entryFile Native path of the .obj file; its directory is the import root and
/// material libraries and textures must resolve inside it.
/// @param options Dry-run selection, companion environment and decoder job system.
/// @param outResult Replaced; on a failure with diagnostics the report is kept.
/// @param outError Set on failure: Invalid (malformed records, zero or out-of-range
/// indices, limits, nothing drawable), NotFound/IoError (entry file), Cancelled, OutOfMemory.
/// @param cancelOrNull Optional cancellation hook polled every few thousand lines.
/// @return true on success.
/// @note Same platform and determinism contract as ImportPbrtBestEffort. The entry is
/// streamed; memory grows with the retained geometry, not the file size.
[[nodiscard]] bool
ImportObjBestEffort(std::string_view entryFile, // ludus-style: abbreviation OBJ names the Wavefront file format
                    const BestEffortOptions& options,
                    BestEffortResult& outResult,
                    CookError& outError,
                    const Cancellation* cancelOrNull = nullptr) noexcept;

/// Import a Ludus scene source (.luscene.json) entry file with the ludus-scene-v1 profile.
/// The document is validated by Ludus::SceneSource; its convex polygons become flat-shaded
/// triangle fans, its emitting materials become required area lights with their exact
/// radiance, and its camera becomes the start view. Emitters reflect as white rough
/// surfaces in LUSCN, which the report records as a warning.
/// @param entryFile Native path of the entry file. Its directory is the import root; a
/// LICENSE.txt or LICENSE.md beside it is recorded like the other importers'.
/// @param options Dry-run selection, companion environment and decoder job system.
/// @param outResult Replaced; on a failure with diagnostics the report is kept.
/// @param outError Set on failure: Invalid (an invalid document, or a scene beyond the
/// cooked profile), NotFound/IoError (entry file), Cancelled, OutOfMemory.
/// @param cancelOrNull Optional cancellation hook polled per object.
/// @return true on success.
/// @note Same platform and determinism contract as ImportPbrtBestEffort.
[[nodiscard]] bool ImportLudusScene(std::string_view entryFile,
                                    const BestEffortOptions& options,
                                    BestEffortResult& outResult,
                                    CookError& outError,
                                    const Cancellation* cancelOrNull = nullptr) noexcept;

/// Import a voxel asset with the voxel-chunk-mesh-v1 profile: a MagicaVoxel .vox file or a
/// hand-written voxel source (.luvox.json).
/// Every cell face between a filled and an empty cell becomes two triangles with that cell's
/// palette material, including across chunk seams and at the grid's bounds; faces between filled
/// cells are left out. Each palette entry in use becomes one mesh and material. The grid's minimum
/// corner is the origin, +Y is up and cells are scaled to metres; .vox files carry no scale and use
/// DEFAULT_MAGICA_VOXEL_CELL_SIZE_MICROMETRES. An emissive entry emits its luminance tinted by its base color.
/// @param entryFile Native path of the entry file. Its directory is the import root; a
/// LICENSE.txt or LICENSE.md beside it is recorded like the other importers'.
/// @param options Dry-run selection and companion environment.
/// @param outResult Replaced; on a failure with diagnostics the report is kept.
/// @param outError Set on failure: Invalid (a malformed file, several .vox models, no filled cell
/// or a mesh beyond the bundle limit), NotFound/IoError (entry file), Cancelled, OutOfMemory.
/// @param cancelOrNull Optional cancellation hook polled per chunk.
/// @return true on success.
/// @note Same platform and determinism contract as ImportPbrtBestEffort.
[[nodiscard]] bool ImportVoxelAsset(std::string_view entryFile,
                                    const BestEffortOptions& options,
                                    BestEffortResult& outResult,
                                    CookError& outError,
                                    const Cancellation* cancelOrNull = nullptr) noexcept;

/// Classify a scene source from its first bytes, falling back to the file name extension
/// only when the content is not decisive (for example a comment-only prefix).
/// GLB magic selects Gltf and MagicaVoxel magic selects Voxel; a JSON object whose first member is
/// `"format": "ludus.scene"` selects LudusScene, one that names `"ludus.voxel-source"` or whose file
/// name ends in .luvox.json selects Voxel and any other leading '{' selects Gltf; an OBJ record keyword
/// selects Obj and a capitalised pbrt directive selects Pbrt.
/// @param prefix Leading bytes of the file (4 KiB is plenty); may be empty.
/// @param fileName Name used only for the extension fallback.
/// @return The detected format, or Unknown.
[[nodiscard]] SceneSourceFormat DetectSceneSourceFormat(std::span<const uint8> prefix,
                                                        std::string_view fileName) noexcept;

/// Read the first 4 KiB of entryFile and classify it with DetectSceneSourceFormat.
/// @param entryFile Native path.
/// @param outFormat Set only on Ok.
/// @return Ok, NotFound, IoError or Unsupported (no native file access on this target).
[[nodiscard]] Status DetectSceneSourceFile(std::string_view entryFile, SceneSourceFormat& outFormat) noexcept;

/// Import entryFile with the best-effort importer selected by DetectSceneSourceFile.
/// @return As the selected importer; Unsupported in outError when the format is unknown,
/// NotFound/IoError when the entry cannot be read.
[[nodiscard]] bool ImportSceneBestEffort(std::string_view entryFile,
                                         const BestEffortOptions& options,
                                         BestEffortResult& outResult,
                                         CookError& outError,
                                         const Cancellation* cancelOrNull = nullptr) noexcept;

/// Write scene.luscn, import-report.json and (when present) LICENSE.txt below output.
/// @param output Native directory; created with its parents when absent.
/// @param result A non-dry-run result.
/// @param outError Set on failure.
/// @return true when every file was atomically replaced.
[[nodiscard]] bool
WriteBestEffortImport(std::string_view output, const BestEffortResult& result, CookError& outError) noexcept;
} // namespace ludus::content::scene_cook
