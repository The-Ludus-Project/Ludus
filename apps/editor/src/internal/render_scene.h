#pragma once

#include "internal/preview_geometry.h"
#include "internal/viewport_tone_curve.h"
#include "internal/world_coverage.h"
#include "internal/world_foliage_build.h"
#include "internal/world_terrain_materials.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/gameplay/camera/evaluation.hpp>
#include <ludus/gameplay/camera/physical_camera.hpp>
#include <ludus/gameplay/playable_world/playable_clouds.h>
#include <ludus/gameplay/weather/weather_simulation.h>
#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/graphics/renderer/atmosphere.hpp>
#include <ludus/graphics/renderer/bounded_field.hpp>
#include <ludus/graphics/renderer/foliage.hpp>
#include <ludus/graphics/renderer/foliage_wind.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/rain.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>
#include <ludus/graphics/renderer/voxel_query.hpp>
#include <ludus/graphics/sprites/sprites.hpp>
#include <ludus/runtime/resources/scene.h>

#include <QHash>
#include <QJsonObject>
#include <QSet>
#include <QSharedPointer>
#include <QVector>

namespace ludus::graphics::renderer
{
struct ViewDescription;
} // namespace ludus::graphics::renderer

namespace ludus::editor
{
class WorldDocument;
class HumanCookSession;
struct PreviewGroom;

/// Where a World's render extraction comes from; one World has at most one source.
enum class RenderSceneSource : foundation::uint8
{
    /// Nothing renders the World yet: no project bindings and no game adapter.
    None,
    /// The project's authoring/render.preview.json, or bundled default-World bindings, supplies renderables.
    ProjectBindings,
    /// The World-demo game extracts its own frame (apps/world_demo render_items).
    WorldDemo,
};
/// Editor-only tint for a surface whose imported material needs a mapping.
inline constexpr foundation::math::Vector4 UNRESOLVED_MATERIAL_TINT{1, 0, 1, 1};

struct PreviewSurface final
{
    bool HasUnresolvedMaterial = false;
    foundation::int32 Texture = -1;
    foundation::math::Vector4 Tint{1, 1, 1, 1};
    /// Straight linear RGBA base color for consumers that sample no textures, such as the
    /// render-graph RendererStatic preview. Authored surfaces use Tint. Cooked surfaces
    /// compute it once at decode: Tint times the linear mean of the base-color texture's mip-zero
    /// RGB, with alpha one because a consumer that samples no texture cannot evaluate an alpha mask.
    /// Untextured cooked surfaces keep their black Tint. The lit and textured paths ignore it.
    foundation::math::Vector4 FlatTint{1, 1, 1, 1};
    bool Repeat = false;
    foundation::float32 Metallic = 0;
    foundation::float32 Roughness = .5F;
    content::scene_format::MaterialScattering Scattering{};
    /// Closure program of a Program-model surface; zero otherwise.
    content::scene_format::MaterialProgram Program{};
    foundation::math::Vector3 Emission{};
    bool IsEmissionTwoSided = false;
    bool IsEmissionDisplayOnly = false;
    bool HasEmissionPower = false;
    foundation::float32 EmissionPower = 0;
    /// Discard where the base texture's alpha is below AlphaCutoff (cooked LUSCN v5 masks);
    /// opaque surfaces ignore texture alpha.
    bool IsAlphaMasked = false;
    foundation::float32 AlphaCutoff = 0;
    /// Cooked v6 linear surface map (RG tangent normal, B roughness, A metallic), or -1.
    foundation::int32 SurfaceTexture = -1;
    /// Cooked v6 sRGB emission colour map multiplying Emission, or -1.
    foundation::int32 EmissionTexture = -1;
    /// Tangent-normal strength of SurfaceTexture; zero without a normal map.
    foundation::float32 NormalScale = 0;
    foundation::float32 CliffRepeatMetres = 0;
    /// Layered terrain images (content/scene_format/terrain_layers.h), all set or all -1. Texture then keeps the baked
    /// colour for views that cannot blend layers.
    foundation::int32 TerrainColorAtlas = -1;
    foundation::int32 TerrainSurfaceAtlas = -1; ///< Linear normal, roughness and metallic atlas.
    foundation::int32 TerrainControl = -1;      ///< Linear layer records, palettes, weights and broad tint.
};
struct PreviewObject final
{
    QString Id;
    QString Name;
    foundation::int32 Mesh = 0;
    foundation::int32 Texture = -1;
    foundation::int32 Surface = -1;
    foundation::math::Affine3 Transform;
    foundation::math::Vector4 Tint{1, 1, 1, 1};
    /// Authored metallic and perceptual roughness of a Renderable, used when Surface is -1.
    foundation::float32 Metallic = 0;
    foundation::float32 Roughness = .5F;
    /// Whether the Renderable stores Metallic or Roughness; a World saved before them stores neither.
    bool HasAuthoredResponse = false;
    /// Authored renderable coverage and per-draw uniform values; Opaque without values when not authored.
    WorldCoverage Coverage;
    /// Set during World extraction for geometry generated by an Aperture component.
    /// World composition encodes its screen material as opaque Diffuse.
    bool IsGeneratedAperture = false;
    /// Derived from a voxel grid's chunk mesh cache; omitted when a graph traces VoxelGrids natively.
    bool IsVoxelChunkMesh = false;
    /// Skin, eye, mouth or hair of a Generated Human. The parts share the entity's Id; the mesh ID tells them apart.
    bool IsHumanPart = false;
    /// Whether Surface, not Tint, holds the authored material, and the mesh ID identifies the object.
    [[nodiscard]] LUDUS_INLINE bool HasGeneratedSurface() const noexcept
    {
        return IsVoxelChunkMesh == true || IsHumanPart == true;
    }
    /// Palette index whose faces a voxel chunk mesh object draws; zero for every other object.
    foundation::uint16 VoxelPalette = 0;
    /// Drawn by RenderScene::Sprites in the Albedo view, where this object's mesh is omitted. Picking, bounds and
    /// every other view keep using the mesh.
    bool IsSprite = false;
    /// Set only in a Sequencer preview copy: the object keeps its index and identity but draws nothing.
    bool IsSequenceHidden = false;
    /// One immutable World generation per species variant shared by all its mesh parts.
    foundation::SharedPtr<const graphics::renderer::FoliageStand> FoliageOrNull = nullptr;
    /// Authored coarse part, used only for a positive projected diameter threshold.
    foundation::uint32 FoliageLodMesh = 0;
    foundation::float32 FoliageLodPixels = 0;
    /// Per-part wind deformation profile. Trunks keep IsAnchored = true.
    graphics::renderer::FoliageWindProfile FoliageWind{};
};
/// Sprites drawn over the raster viewport in place of the objects marked PreviewObject::IsSprite.
struct PreviewSprites final
{
    /// Complete checked sprite atlas; empty when the scene draws no sprites.
    QByteArray Atlas;
    /// Sprites of the extraction, at most one per object.
    QVector<graphics::sprites::WorldSprite> Sprites;
    /// Digest of the atlas and sprites; a prepared GPU generation is reused only while it is unchanged.
    QByteArray Identity;
    [[nodiscard]] LUDUS_INLINE bool IsPresent() const noexcept
    {
        return Atlas.isEmpty() == false;
    }
};
/// One mesh of a foliage species, drawn at every placement of one set.
struct PreviewFoliagePart final
{
    /// Mesh, surface, stand and LOD. Its transform is the identity: the stand holds World matrices.
    PreviewObject Draw;
    /// Object the plants grow on; empty for a cooked scene loaded without its World.
    QString TerrainId;
    /// Index into RenderScene::FoliageSets.
    foundation::uint32 Set = 0;
    /// Persistent species key in the set's pages.
    foundation::uint64 SpeciesKey = 0;
    /// Mesh variant of the species in the set's pages.
    foundation::uint32 Variant = 0;
    /// Placements in the stand.
    foundation::uint32 PlantCount = 0;
    /// Whether distant camera views may thin the placements.
    bool IsCosmetic = false;
};
/// Cooked foliage of one terrain at its World position.
struct PreviewFoliageSet final
{
    foundation::uint64 SourceId = 0;
    foundation::uint64 DomainId = 0;
    foundation::uint64 TerrainRevision = 0;
    foundation::float32 SampleMetres = 1;
    foundation::math::Vector3 OriginWorld{};
    /// LUFOL page set.
    QByteArray Pages;
};
struct PreviewCamera final
{
    QString Id;
    QString Name;
    QString FollowId;
    gameplay::camera::CameraSample Sample;
    gameplay::camera::CameraTrace Trace;
};
/// Viewpoint an imported scene opens at: the World level's `camera`, which an import sets from
/// the source scene's camera (or frames on its bounds) and "Set start view" replaces.
struct PreviewStartView final
{
    foundation::math::Vector3d EyeWorld{};
    /// Point looked at; its distance from the eye becomes the editor camera's orbit distance.
    foundation::math::Vector3d TargetWorld{};
    foundation::math::Vector3 UpWorld{0, 1, 0};
    /// Vertical field of view in radians, in (0, pi). With a physical focal length this is a copy resolved for the
    /// default aspect; ComputeStartViewFov gives the value for a viewport.
    foundation::float32 VerticalFov = 1;
    /// Whether the World's camera has physical settings.
    bool HasPhysicalSettings = false;
    /// Valid sensor, lens, shutter and exposure settings when HasPhysicalSettings; the defaults otherwise.
    gameplay::camera::PhysicalCameraSettings Physical{};
};
/// Light SourceId of an authored World light entity, and the object SourceId of an authored
/// renderable, as World composition writes them: a nonzero digest of the entity key.
[[nodiscard]] foundation::uint64 ComputeEntitySourceId(const QString& entityKey);
/// Parse a level `camera` object ({eye, target, up, fov} and optional physical, world units and radians). Failure,
/// including a degenerate view, a field of view outside (0, pi) or invalid physical settings, preserves outView.
[[nodiscard]] bool TryParseStartView(const QJsonObject& camera, PreviewStartView& outView);
/// Level `camera` object describing view; the inverse of TryParseStartView.
[[nodiscard]] QJsonObject MakeStartViewJson(const PreviewStartView& view);
/// A simulated calendar and weather shown in place of the World's starting ones. It changes neither World nor scene.
struct PreviewEnvironment final
{
    /// Whether UtcDays replaces the Earth lights' date and time.
    bool HasCalendar = false;
    /// Fractional UTC days since 2000-01-01 12:00 UTC.
    foundation::float64 UtcDays = 0;
    /// Whether CloudDeck and CloudDisplacementWorld replace the climate's clouds.
    bool HasWeather = false;
    first_person::PlayableClouds CloudDeck;
    graphics::renderer::RainDescription Rain{};
    /// Presentation wind snapshot mirrored from GameplayWeather for foliage deformation.
    graphics::renderer::FoliageWindDescription FoliageWind{};
    /// Distance the cloud wind has carried the clouds, in World metres.
    foundation::math::Vector3d CloudDisplacementWorld{};

    [[nodiscard]] friend bool operator==(const PreviewEnvironment&, const PreviewEnvironment&) noexcept = default;
};
struct PreviewViewOptions final
{
    foundation::int32 Camera = -1;
    foundation::math::Vector2 OrbitDegrees{25, 20};
    foundation::float32 Distance = 3;
    foundation::uint32 Width = 0, Height = 0;
    bool Reference = false;
    const foundation::math::Vector3* OrbitCenter = nullptr;
    foundation::float32 OrbitRadius = 0;
    const gameplay::camera::CameraSample* EditorCameraOrNull = nullptr;
    /// Replace an infinite perspective lens by a finite one whose far plane encloses the World's
    /// geometry from the camera, keeping the viewport's reverse-Z depth. A loaded sky-only World
    /// (no objects, an Atmosphere request) or one of only unbounded analytic surfaces uses the minimum far
    /// distance; any other scene without geometry bounds, including an unloaded one, fails.
    bool ShouldUseFiniteFar = false;
    /// Produce DepthConvention::Conventional (near 0, far 1, Less) instead of the viewport's
    /// reverse-Z. Implies ShouldUseFiniteFar, so clip z can be rewritten as w - z exactly.
    bool ShouldUseConventionalDepth = false;
    /// Optional precomputed TryGetBounds({}) result for this scene, borrowed for the call.
    /// A finite far plane is then bounded without transforming every vertex again.
    /// Null computes the bounds; a caller must not pass bounds of a different scene or transforms.
    const foundation::math::Aabb3* BoundsWorldOrNull = nullptr;
};
/// Authored photometry and Earth preset inputs retained for transient editor sampling.
/// The World's one bounded homogeneous absorbing medium (an `absorbingMedium` entity,
/// internal/world_absorbing_medium.h). Only RT1 reference captures with the CPU oracle or GPU compute transport
/// it; raster, GPU preview and render graph views ignore it.
struct PreviewMedium final
{
    /// Entity key of the medium, or empty when the World has none.
    QString Id;
    /// Entity name, for messages.
    QString Name;
    /// Closed outward-wound boundary in world metres, three corners per triangle, as
    /// graphics::renderer::ReferenceMediumDescription::BoundaryCornersWorld expects.
    QVector<foundation::math::Vector3> BoundaryCornersWorld;
    /// Linear RGB absorption coefficient per world metre, each channel in [0, MAX_MEDIUM_ABSORPTION_PER_WORLD].
    foundation::math::Vector3 AbsorptionPerWorld{};
    /// Whether the World has a medium.
    [[nodiscard]] LUDUS_INLINE bool IsPresent() const noexcept
    {
        return BoundaryCornersWorld.isEmpty() == false;
    }
};
struct PreviewEarthLight final
{
    QJsonObject Properties;
    graphics::renderer::DirectLight Authored;
};
/// One SDK-cooked browser configuration, named and ordered by the project binding.
struct PreviewBrowserGraphChoice final
{
    QString Name;
    QString PackagePath;
    [[nodiscard]] bool operator==(const PreviewBrowserGraphChoice&) const = default;
};
/// The shared asset keeps Instance valid across copies of the preview snapshot.
struct PreviewVoxel final
{
    QString Id;
    foundation::SharedPtr<const graphics::renderer::VoxelAsset> Asset;
    QByteArray AssetSha256; ///< Digest of the asset file's bytes; empty for a grid edited since it was read.
    graphics::renderer::VoxelInstance Instance;
    foundation::uint64 Revision = 1;
};

/// One enabled distance field of the World, drawn by the Field provider.
struct PreviewField final
{
    QString Id;                                   ///< Entity key.
    QString Name;                                 ///< Entity name, for messages.
    graphics::renderer::BoundedField Instance;    ///< Admitted shape; MaterialIndex is set by the extraction.
    foundation::math::Vector3 BaseColor{1, 1, 1}; ///< Linear reflectance in [0,1].
    foundation::float32 Metallic = 0;             ///< [0,1].
    foundation::float32 Roughness = 1;            ///< Perceptual roughness in [0.045,1].
};
/// The World's enabled virtual detector: a passive measurement window that only the Detector tab and render graphs with
/// detector passes read. No raster graph or ray meets it.
struct PreviewVirtualDetector final
{
    QString Id;   ///< Entity key; empty when the World has none.
    QString Name; ///< Entity name, for messages.
    graphics::renderer::VirtualDetector Detector{};
    foundation::float32 WindowWidth = 0;  ///< Width in metres before the Transform scale, for the drag outline.
    foundation::float32 WindowHeight = 0; ///< Height in metres before the Transform scale.
    [[nodiscard]] bool IsPresent() const noexcept
    {
        return Id.isEmpty() == false;
    }
};
/// One enabled analytic sphere, unbounded plane, half-plane or planar mask of the World, drawn by the Analytic
/// provider.
struct PreviewAnalyticSurface final
{
    QString Id;                      ///< Entity key.
    QString Name;                    ///< Entity name, for messages.
    foundation::uint64 SourceId = 0; ///< ComputeRenderSceneSourceId of Id; kept across save and reopen.
    graphics::renderer::AnalyticSurfaceKind Kind = graphics::renderer::AnalyticSurfaceKind::Sphere;
    graphics::renderer::PlanarMask Mask{};    ///< Valid openings of a PlanarMask.
    foundation::math::Affine3 ShapeToWorld{}; ///< A sphere's radius is its scale.
    bool IsCoveredSideFlipped =
        false; ///< Already applied to ShapeToWorld. Gizmo candidates still use the authored pose.
    foundation::math::Vector3 BaseColor{1, 1, 1}; ///< Linear reflectance in [0,1].
    foundation::float32 Metallic = 0;             ///< [0,1].
    foundation::float32 Roughness = 1;            ///< Perceptual roughness in [0.045,1].
};
using TerrainMaterialCache = QHash<QString, TerrainMaterialLayers>;
/// Cook caches of Generated Humans by entity, shared by successive extractions (internal/world_human_cook.h).
using WorldHumanCache = QHash<QString, QSharedPointer<HumanCookSession>>;

/// Read a bounded regular file inside a project folder.
/// @param relative Project-relative path; parent folders and links are refused.
/// @param outBytes Replaced on success.
/// @param outError Names the file and what is wrong with it.
[[nodiscard]] bool ReadProjectAsset(const QString& projectRoot,
                                    const QString& relative,
                                    QByteArray& outBytes,
                                    QString& outError,
                                    foundation::int64 maximumBytes);

// Private extraction adapter: project bindings name existing World properties.
// Load validates every file before replacing output; no game code is executed.
struct RenderScene final
{
    // Compile the nested Qt container copies and releases once for all scene consumers.
    RenderScene() = default;
    ~RenderScene();
    RenderScene(const RenderScene& other);
    RenderScene(RenderScene&& other) noexcept;
    RenderScene& operator=(const RenderScene& other);
    RenderScene& operator=(RenderScene&& other) noexcept;

    // Immutable decoded snapshot shared by every retained copy of the scene
    // (workspace, load job, preview residency, GPU generation, static-lighting
    // bake). The last holder to release it, on any thread, destroys it.
    foundation::SharedPtr<const resources::SceneDefinition> Definition;
    QString LogicalId;
    /// World draft that this scene shows, or null for a scene without a World. World Data reads the same draft, so
    /// records and visibility always describe one World state.
    QSharedPointer<const WorldDocument> SourceWorld;
    /// Requested configuration first, followed by raster fallbacks in author preference order.
    QVector<PreviewBrowserGraphChoice> BrowserGraphChoices;
    QString BrowserGraphProblem;
    bool Lit = false;
    graphics::renderer::LightSelection AuthoredLights{};
    /// Entity names of the authored lights by source ID, for lighting-view menus and legends. Kept through Merge;
    /// imported lights have none.
    QHash<foundation::uint64, QString> LightNames;
    /// Explicit source wavelengths in metres. The cooked light table omits them, so retain them across switches.
    QHash<foundation::uint64, foundation::float32> LightWavelengthsWorld;
    /// Imported mesh entity by authored light source. During extraction these lights are fixture-local.
    /// Composition resolves them against the cooked mesh placement and keeps the associations for edits.
    QHash<foundation::uint64, QString> LightFixtures;
    /// Source ID of the light that each mesh entity's Display-only glow follows, including disabled lights.
    QHash<QString, foundation::uint64> FixtureGlowLights;
    /// Source IDs of enabled authored lights excluded from raster shadow-map assignment.
    /// Kept with the World snapshot when cooked lighting is composed or switched.
    QVector<foundation::uint64> RasterUnshadowedLightIds;
    /// Enabled authored analytic sources that opted into the shared always-on bake.
    QVector<foundation::uint64> AlwaysOnLightIds;
    graphics::renderer::AtmosphereDescription Atmosphere{};
    graphics::renderer::RainDescription Rain{};
    graphics::renderer::FoliageWindDescription FoliageWind{};
    bool IsAtmosphereSunSwitchedOff = false;
    bool IsAtmosphereMoonSwitchedOff = false;
    QString AtmosphereStatus;
    /// Enabled Earth lights, before the clock is applied. Imported and static lights are absent.
    QVector<PreviewEarthLight> EarthLights;
    graphics::renderer::GiProbeGrid ProbeGrid{};
    QVector<foundation::uint64> GiProbeReceiverIds;
    /// Authored receiver entity keys used to resolve actual draw IDs after composition.
    QSet<QString> GiProbeReceiverEntityIds;
    /// Authored Fluid Surface entities that use the built-in optical material.
    QSet<QString> ProceduralWaterEntityIds;
    /// Enabled World panel luminaires (the preview descriptor's `luminaire` binding), admitted by
    /// NormalizePanelLuminaires; each SourceId is its entity key's source identity. They light only scene shaders
    /// that read them, such as the slice-sampling-luminaire template, and Merge keeps the authored snapshot's.
    graphics::renderer::PanelLuminaireSelection Luminaires{};
    /// Project-owned luminaire property binding; empty when the preview descriptor declares none.
    QJsonObject LuminaireBinding;
    /// Enabled analytic surfaces (the preview descriptor's `analyticSurface` binding), at most MAX_ANALYTIC_SURFACES.
    /// Merge keeps the authored snapshot's. Bounds include spheres and never planes, which have no extent.
    QVector<PreviewAnalyticSurface> AnalyticSurfaces;
    QVector<PreviewVoxel> Voxels;
    /// Enabled distance fields, at most MAX_BOUNDED_FIELDS. Merge keeps the authored snapshot's.
    QVector<PreviewField> DistanceFields;
    /// The World's virtual detector; absent unless an authored entity declares one. Merge keeps the authored
    /// snapshot's.
    PreviewVirtualDetector Detector;
    /// Project-owned analytic surface property binding; empty when the preview descriptor declares none.
    QJsonObject AnalyticSurfaceBinding;
    /// The World's absorbing medium; absent unless an authored entity declares one. Merge keeps the authored
    /// snapshot's, and its edits change Identity like any World edit.
    PreviewMedium Medium;
    // Worker decode; no source importer, engine code execution or device access.
    [[nodiscard]] static bool LoadCooked(const QByteArray& bytes,
                                         const QJsonObject& level,
                                         RenderScene& output,
                                         QString& error,
                                         const QJsonObject& revisions);
    // Combine schema-bound entities and imported geometry before renderer admission. On success,
    // encodedOrNull optionally receives the exact LUSCN payload that passed runtime decoding.
    [[nodiscard]] static bool Merge(const RenderScene& authored,
                                    const QByteArray& cooked,
                                    const QJsonObject& level,
                                    RenderScene& outScene,
                                    QString& outError,
                                    const QJsonObject& revisions,
                                    QByteArray* encodedOrNull = nullptr);
    /// @brief Merge like Merge, reusing loaded, the LoadCooked result of the same cooked bytes, level and revisions.
    ///
    /// Without authored geometry or lights the result is loaded with the World's bindings adopted; otherwise the
    /// composition reads loaded's decoded definition instead of decoding cooked again. Either way the bundle is not
    /// decoded a second time. outScene may be loaded itself. Failure leaves outScene unchanged and sets outError.
    /// @param loaded Scene LoadCooked produced from cooked; without a decoded definition cooked is decoded instead.
    [[nodiscard]] static bool MergeLoaded(const RenderScene& authored,
                                          const QByteArray& cooked,
                                          const QJsonObject& level,
                                          const RenderScene& loaded,
                                          RenderScene& outScene,
                                          QString& outError,
                                          const QJsonObject& revisions);
    /// The enabled analytic lights of a cooked definition, normalized as LoadCooked presents them.
    /// Failure (more lights than the viewport admits) preserves outLights.
    [[nodiscard]] static bool LoadCookedLights(const resources::SceneDefinition& scene,
                                               graphics::renderer::LightSelection& outLights,
                                               QString& outError);
    /// Immutable material page inputs for the next extraction and for viewport picking, by terrain entity.
    TerrainMaterialCache TerrainMaterials;
    /// River lines and lake shores of authored water in terrain-local space, by terrain entity.
    QHash<QString, QList<QList<foundation::math::Vector3>>> TerrainWaterLines;
    /// Cooked foliage by terrain entity, for the Paint Foliage dock and the next incremental cook.
    WorldFoliageCache Foliage;
    /// Cook caches of the Generated Humans in this scene, for the next extraction.
    WorldHumanCache Humans;
    /// Foliage page sets and the parts drawn from them, after every object.
    QVector<PreviewFoliageSet> FoliageSets;
    QVector<PreviewFoliagePart> FoliageParts;
    QVector<PreviewMesh> Meshes;
    QVector<PreviewTexture> Textures;
    QVector<PreviewObject> Objects;
    /// Authored entity keys that opt their visible mesh instances into editor walking collision.
    QSet<QString> StaticColliderEntityIds;
    QVector<PreviewSurface> Surfaces;
    QVector<PreviewCamera> Cameras;
    PreviewSprites Sprites;
    /// Display curve of the Albedo view. A scene that shows a game's own image uses that game's curve.
    graphics::renderer::ToneCurve DisplayCurve = VIEWPORT_TONE_CURVE;
    /// Immutable, world-space geometry for reference capture only. Shared across frozen generations.
    foundation::SharedPtr<const PreviewGroom> GroomOrNull;
    foundation::math::Vector3 Center{};
    foundation::float32 Radius = 1;
    QByteArray Identity;
    QByteArray PacketIdentity;
    QByteArray AssetsIdentity;
    /// Identity before ApplyLightSwitches disabled any source; empty while nothing is disabled.
    QByteArray UnswitchedIdentity;
    /// Digest of the disabled light sources this scene presents; empty while nothing is disabled.
    /// Lighting keys hash it because the switched emission is not part of the definition.
    QByteArray LightSwitchIdentity;
    QJsonObject RenderableBinding;
    /// Project-owned position/Euler-degree/scale property binding for viewport manipulation.
    QJsonObject TransformBinding;
    /// Project-owned light binding ({component, properties}); empty when the World binds no lights.
    QJsonObject LightBinding;
    /// Camera the viewport looks through until the user picks another; -1 is the editor camera.
    foundation::int32 DefaultCamera = -1;
    /// Level start view of an imported scene; absent for Worlds without a scene level.
    /// Not part of Identity, so changing only the start view never reloads GPU resources.
    PreviewStartView StartView;
    bool HasStartView = false;
    /// Choose the extraction source for a World in a project root; reads only file metadata.
    [[nodiscard]] static RenderSceneSource GetSource(const QString& root, const WorldDocument& world);
    /// Load authored objects. Disable lighting composition when passing this snapshot to Merge,
    /// which must consume the original mesh data rather than an already cooked scene.
    [[nodiscard]] static bool Load(const QString& root,
                                   const WorldDocument& world,
                                   RenderScene& outScene,
                                   QString& outError,
                                   bool shouldComposeLighting = true,
                                   const TerrainMaterialCache& previousMaterials = {},
                                   const WorldFoliageCache& previousFoliage = {},
                                   const WorldHumanCache& previousHumans = {});
    /// Derive a private capture scene omitting one mesh instance by editor ID. Geometry and material bindings
    /// for the other objects and the original World are preserved. Failure leaves outScene unchanged.
    [[nodiscard]] bool TryExcludeCaptureObject(const QString& objectId, RenderScene& outScene, QString& outError) const;
    /// Copy the atmosphere with preview light switches applied.
    [[nodiscard]] graphics::renderer::AtmosphereDescription GetAtmosphereForView() const noexcept;
    /// Apply one Earth instant to this detached render snapshot. Failure preserves the snapshot.
    [[nodiscard]] bool TrySampleEarthTime(foundation::float64 utcDays, QString& outError);
    /// Show an environment in this detached render snapshot. Clouds change only when the World's climate drives them,
    /// and the sky only with an enabled Earth light; other content is preserved.
    void ApplyEnvironment(const PreviewEnvironment& environment);
    /// Describe the saved start camera at the output extent without navigating the live viewport.
    [[nodiscard]] bool DescribeSavedView(foundation::uint32 width,
                                         foundation::uint32 height,
                                         bool shouldUseConventionalDepth,
                                         graphics::renderer::ViewDescription& outView,
                                         QString& outError) const;
    /// Illuminance in lux that the presented directional lights deliver to a plane facing upWorld: each light's
    /// luminance (BT.709 weights of its colour times its lux) times the cosine of its incidence, when positive.
    /// The Atmosphere's linked Sun is skipped, because MeterAtmosphereIlluminance meters it after transmittance.
    /// Switched-off lights are not presented and add nothing. Point, spot and area lights are not metered.
    /// @param upWorld Unit-length normal of the metered plane, normally the Atmosphere's SurfaceUpWorld.
    [[nodiscard]] foundation::float64 MeterDirectionalIlluminance(foundation::math::Vector3 upWorld) const noexcept;
    /// Whether an authored light drives this mesh entity's Display-only glow and currently gives no light: disabled,
    /// switched off in the Lights list, hidden by a sequence, or authored at zero. The viewport does not play Flicker.
    [[nodiscard]] bool IsFixtureGlowDark(const QString& entityId) const noexcept;
    /// True when a loaded World has neither drawable objects, analytic surfaces nor an Atmosphere request.
    [[nodiscard]] bool ShouldUseEmptyWorldView() const noexcept;
    /// Bounds of the extracted visible objects, analytic spheres and the detector window, or one selected stable ID;
    /// failure preserves output. Unbounded planes contribute nothing, so a World of planes, or a selected plane, has no
    /// bounds.
    [[nodiscard]] bool TryGetBounds(const QString& id, foundation::math::Aabb3& outBoundsWorld) const noexcept;
    // camera=-1 selects the independent editor orbit. All failures preserve output.
    // Cooked scenes (Definition set) read their geometry from the definition for bounds.
    [[nodiscard]] bool
    View(const PreviewViewOptions& options, graphics::renderer::ViewDescription& outView, QString& outError) const;
};
/// Whether a surface blends terrain layers, which only the lit material programs can draw.
[[nodiscard]] bool HasTerrainLayers(const RenderScene& scene) noexcept;
/// The stable nonzero source identity RenderScene::Load gives the light, luminaire or object of World entity key
/// entityKey (WorldDocument::GetEntityKey).
[[nodiscard]] foundation::uint64 ComputeRenderSceneSourceId(const QString& entityKey);
/// Source identity of one surface of a screen that needs several. The first keeps ComputeRenderSceneSourceId.
[[nodiscard]] foundation::uint64 ComputeScreenIntervalSourceId(const QString& entityKey, qsizetype interval);
/// Mesh-local positions of scene mesh meshIndex, from the cooked Definition when the scene has one and from the
/// authored PreviewMesh otherwise. meshIndex must index scene.Meshes; the view borrows the scene's storage.
[[nodiscard]] foundation::BorrowedView<const foundation::math::Vector3>
GetRenderSceneMeshPositions(const RenderScene& scene, foundation::int32 meshIndex) noexcept;
/// @brief World bounds of every object of scene by object ID (the World entity key), in one pass.
///
/// Each mesh's local box is measured once and its corners transformed per instance, so the cost is the scene's
/// vertex count plus its instance count and a rotated object's box encloses its vertices loosely. Instances of one ID
/// share a box. Objects with invalid geometry are left out.
[[nodiscard]] QHash<QString, foundation::math::Aabb3> CollectSceneObjectBounds(const RenderScene& scene);
/// Triangle-list indices of scene mesh meshIndex, from the same storage as GetRenderSceneMeshPositions.
[[nodiscard]] foundation::BorrowedView<const foundation::uint32>
GetRenderSceneMeshIndices(const RenderScene& scene, foundation::int32 meshIndex) noexcept;
/// Mip-zero texture coordinates of scene mesh meshIndex, one per position, from the same storage as
/// GetRenderSceneMeshPositions.
[[nodiscard]] foundation::BorrowedView<const foundation::math::Vector2>
GetRenderSceneMeshUvs(const RenderScene& scene, foundation::int32 meshIndex) noexcept;
/// @brief Linear RGB factor that object's emission map applies to its emission, averaged over the placed surface.
///
/// Scales the substitute light and lighting totals of a texture-modulated emitter. Texels outside the object's texture
/// coordinates do not count, so a lamp that uses part of a shared image keeps its own brightness. Triangles are
/// weighted by world area. Texels are blended and addressed like the renderer's linear sampler, within a fixed sample
/// budget, so a map with more texels than samples gives a close estimate. Alpha masks are ignored.
/// @return One without an emission map or a surface with area.
[[nodiscard]] foundation::math::Vector3 ComputeEmissionMapMean(const RenderScene& scene,
                                                               const PreviewObject& object) noexcept;
/// Area-weighted vertex normals for an authored PreviewMesh, whose document carries none.
/// Lit programs and the render-graph forward path need a normal per vertex. A vertex that only
/// degenerate triangles use gets +Y, so every normal is unit length. Triangles with an index outside
/// Positions are skipped; their consumers reject the mesh.
/// @return One normal per entry of mesh.Positions.
[[nodiscard]] QVector<foundation::math::Vector3> ComputePreviewMeshNormals(const PreviewMesh& mesh);
/// Intersect a mesh-space ray with one triangle in double precision, from either side.
/// @return True with outDistance, the nonnegative ray parameter of the hit; false preserves outDistance.
[[nodiscard]] bool IntersectRenderSceneTriangle(const foundation::math::Ray3& rayMesh,
                                                foundation::math::Vector3 positionMeshA,
                                                foundation::math::Vector3 positionMeshB,
                                                foundation::math::Vector3 positionMeshC,
                                                foundation::float64& outDistance) noexcept;
/// Nearest hit of a world ray with the scene's visible objects, brute force over every triangle; for one-off editor
/// queries, not per frame. outDistanceWorld is in units of the ray direction's length.
/// @param outObjectIndexOrNull When not null, receives the index in scene.Objects of the object hit.
/// @return False when nothing is hit; outDistanceWorld and *outObjectIndexOrNull are then unchanged.
[[nodiscard]] bool TryTraceRenderSceneRay(const RenderScene& scene,
                                          const foundation::math::Ray3& rayWorld,
                                          foundation::float64& outDistanceWorld,
                                          foundation::usize* outObjectIndexOrNull = nullptr) noexcept;
} // namespace ludus::editor
