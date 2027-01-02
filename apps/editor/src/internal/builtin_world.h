#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/identity/uuid.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/camera.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
class WorldDocument;
struct RenderScene;
inline constexpr QLatin1StringView WORLD_LIGHT_FIXTURE_MESH{"fixtureMesh"};
/// Whether the displayed glow of the light's Fixture mesh follows the light's current brightness. Absent means
/// constant.
inline constexpr QLatin1StringView WORLD_LIGHT_FIXTURE_GLOW{"fixtureGlow"};
/// Create an editable analytic light and set the selected imported slot to Display-only in one World undo step.
/// The initial position and photometry are estimated from the presented mesh. Failure preserves the World.
[[nodiscard]] bool CreateWorldSubstituteLight(WorldDocument& inoutWorld,
                                              const foundation::identity::EntropySource& entropy,
                                              const RenderScene& presented,
                                              const QString& meshId,
                                              bool isSpot,
                                              QString& outId,
                                              QString& outError);
/// Whether this entity is an editable analytic World light that can be linked to a fixture.
[[nodiscard]] bool CanLinkWorldSubstituteLight(const QJsonObject& entity);
/// Attach existing World lights and set the imported slot to Display-only in one undoable edit.
/// Preserve each light's world position and optical axis. Failure preserves the World.
[[nodiscard]] bool LinkWorldSubstituteLights(WorldDocument& inoutWorld,
                                             const RenderScene& presented,
                                             const QString& meshId,
                                             const QStringList& lightIds,
                                             QString& outError);
/// Re-express a light pose when its fixture changes. Empty fixture keys mean world space.
[[nodiscard]] bool RebaseWorldLightTransform(const RenderScene& presented,
                                             const QString& oldFixture,
                                             const QString& newFixture,
                                             bool isSpot,
                                             QJsonObject& inoutTransform,
                                             QString& outError);
/// True only for the editor-owned default schema; project schemas keep their own contracts.
[[nodiscard]] bool IsBuiltInWorld(const WorldDocument& world);
/// Read a bundled default-World asset. Failure preserves outBytes.
[[nodiscard]] bool ReadBuiltInWorldAsset(const QString& name, QByteArray& outBytes, QString& outError);
/// Euler X rotation, in degrees, that turns a light's or luminaire's -Z emission straight down.
inline constexpr foundation::float32 WORLD_LUMINAIRE_DOWNWARD_DEGREES = -90;
/// Half extent of the Luminaire preset in metres: a 0.7 m panel.
inline constexpr foundation::float32 WORLD_LUMINAIRE_DEFAULT_HALF_EXTENT =
    graphics::renderer::DEFAULT_PANEL_LUMINAIRE_HALF_EXTENT;
/// Transform and size of a new default-schema luminaire entity.
struct WorldLuminairePlacement final
{
    foundation::math::Vector3 PositionWorld{};   ///< Panel center, the transform's position in metres.
    foundation::math::Vector3 RotationDegrees{}; ///< The transform's Euler rotation; the panel emits along its -Z.
    foundation::float32 HalfExtentWorld = WORLD_LUMINAIRE_DEFAULT_HALF_EXTENT; ///< The luminaire's halfExtent.
};
/// Create a luminaire entity (transform and luminaire components, schema defaults otherwise) in a default World as
/// one validated, undoable history transaction. Failure preserves the document and outId. Editor thread only.
[[nodiscard]] bool CreateWorldLuminaire(WorldDocument& inoutWorld,
                                        const foundation::identity::EntropySource& entropy,
                                        const WorldLuminairePlacement& placement,
                                        QString& outId,
                                        QString& outError);
/// Transform and illuminance of a new default-schema sun: a directional light entity.
struct WorldSunPlacement final
{
    /// The transform's position in metres. A directional light ignores it; it only places the viewport gizmo.
    foundation::math::Vector3 PositionWorld{};
    /// The transform's Euler rotation in degrees; the light shines along its -Z.
    foundation::math::Vector3 RotationDegrees{};
    /// The light's intensity: illuminance in lux on a surface facing the sun.
    foundation::float32 IlluminanceLux = 0;
};
/// Create a directional light entity named "Sun" with the Static Sun role in a
/// default World as one validated, undoable history transaction. Failure preserves the document and outId. Editor
/// thread only.
[[nodiscard]] bool CreateWorldSun(WorldDocument& inoutWorld,
                                  const foundation::identity::EntropySource& entropy,
                                  const WorldSunPlacement& placement,
                                  QString& outId,
                                  QString& outError);
/// Check whether a default World entity has the First Person Player component.
[[nodiscard]] bool HasWorldFirstPersonPlayer(const WorldDocument& world, const QString& id);
/// Read an applied player spawn. The eye is in metres and outSpeed is in metres per second.
/// On failure, preserve both outputs and report how to repair the entity.
[[nodiscard]] bool ReadWorldFirstPersonPlayer(const WorldDocument& world,
                                              const QString& id,
                                              gameplay::camera::CameraSample& outCamera,
                                              foundation::float32& outSpeed,
                                              QString& outError);
/// Built-in component that admits an entity's visible mesh to editor walking collision.
[[nodiscard]] QString GetStaticColliderComponentId();
/// Built-in component that keeps an entity out of the World's cells: it stays loaded wherever the player is.
[[nodiscard]] QString GetAlwaysLoadedComponentId();
/// True when a default World entity has mesh geometry and can receive a Static Collider.
[[nodiscard]] bool CanAttachWorldStaticCollider(const QJsonObject& entity);
/// Collect the stable keys of default World entities with an applied Static Collider.
[[nodiscard]] QSet<QString> GetWorldStaticColliderEntityIds(const WorldDocument& world);
/// Built-in component key of a cooked voxel grid.
[[nodiscard]] QString GetVoxelComponentId();
/// Built-in component key of a Generated Human.
[[nodiscard]] QString GetGeneratedHumanComponentId();
/// Built-in component key of a bounded distance field.
[[nodiscard]] QString GetDistanceFieldComponentId();
/// Built-in component key of an analytic sphere or unbounded plane.
[[nodiscard]] QString GetAnalyticSurfaceComponentId();
/// Built-in Atmosphere component key.
[[nodiscard]] QString GetWorldAtmosphereComponentId();
/// Detect a built-in Atmosphere Sun or Moon reference field.
[[nodiscard]] bool IsWorldAtmosphereLightField(const QString& component, const QString& field);
/// Find World entities carrying the built-in Atmosphere component.
[[nodiscard]] QJsonArray FindWorldAtmosphereEntities(const QJsonObject& document);
/// Check whether an entity can supply the Atmosphere with a directional light.
[[nodiscard]] bool IsWorldAtmosphereLight(const QJsonObject& entity);
/// Create one bundled World preset as one validated history transaction.
/// "Aperture Slit" creates a default-sized aperture screen at the origin (internal/world_aperture.h).
/// "Absorbing Medium" creates a 1 m absorbing box at the origin (internal/world_absorbing_medium.h).
/// Failure preserves the document and outId. Must run on the editor thread.
[[nodiscard]] bool CreateWorldObject(WorldDocument& inoutWorld,
                                     const foundation::identity::EntropySource& entropy,
                                     const QString& preset,
                                     QString& outId,
                                     QString& outError);
} // namespace ludus::editor
