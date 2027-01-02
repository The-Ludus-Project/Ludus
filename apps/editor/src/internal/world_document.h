#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/identity/uuid.hpp>
#include <ludus/foundation/math/transform.hpp>

#include <ludus/content/scene_format/playable_world.h>

#include "internal/document_history.h"
#include "internal/light_switches.h"
#include "internal/world_planar_screen.h"
#include "internal/world_properties.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QLatin1StringView>
#include <QList>
#include <QSharedPointer>
#include <QString>
#include <QStringList>
#include <QVector>

namespace ludus::editor
{
inline constexpr QLatin1StringView WORLD_TRANSFORM_PARENT{"transformParent"};
struct WorldEnvironmentComparison;
struct WorldEnvironmentState;
inline constexpr QLatin1StringView WORLD_RASTER_SHADOWS{"rasterShadows"};
/// World member that saves a World-demo room's scatter overrides and accepted placements; its layout is the sample
/// game's, and the registered WorldDemoSupport validates it.
inline constexpr QLatin1StringView WORLD_SCATTER_GENERATION{"scatter_generation"};
/// Text for each row of a list the author chooses from: its name, followed by its label in parentheses when another row
/// has the same name ("Point Light (point-light-2)"). Choosers share this form, so an entity found in one can be
/// recognized in the next. Thanks to Gustavs Cirulis (Intercom), "Building a foundation of excellence: Intercom's 9
/// fundamentals of great interaction design" (2021), section 1, for the advice to show an object one way everywhere:
/// https://www.intercom.com/blog/fundamentals-good-interaction-design
/// @param labels The unique label of each row, in the order of `names`; see WorldDocument::GetEntityLabel.
[[nodiscard]] QStringList MakeChoiceNames(const QStringList& names, const QStringList& labels);

// Private, declarative authoring boundary. IDs persist as strings; runtime
// EntityId handles and component layout remain owned by each game's adapter.
// Whole candidates validate before publication. No project code is executed.
//
// Version-1 Worlds name entities by a scoped `id`. Version-2 records add a
// document AssetId and name each entity by its SourceObjectId `uuid`, keeping the
// version-1 ID as a readable `label`
// (docs/architecture/object-handles-uuid.md#stage-3-uuid-authoring-records).
// Each document keeps the version it was opened with: a version-1 World is never
// converted implicitly. Every entity-key parameter and output below is the
// version-2 `uuid` or the version-1 `id` (see GetEntityKey()).
class WorldDocument final
{
public:
    /// Largest UTF-8 display name of a World entity.
    static constexpr foundation::int64 MAX_NAME_BYTES = 128;
    /// Most entities a World admits beside the objects of its imported scene.
    static constexpr foundation::int32 MAX_AUTHORED_ENTITIES = content::scene_format::MAX_AUTHORED_WORLD_ENTITIES;
    /// Most entities one World admits; validation rejects a larger entity list. Every object of an
    /// import-profile scene (the cooked bundle's limit, e.g. Bistro's one object per material) fits
    /// beside the authored entities.
    static constexpr foundation::int32 MAX_ENTITIES = content::scene_format::MAX_WORLD_ENTITIES;
    /// Encoded bytes the World budget reserves for each admitted entity.
    static constexpr foundation::int64 MAX_ENTITY_BYTES = 4096;
    /// Largest encoded World document, compact JSON with its terminator.
    static constexpr foundation::int64 MAX_BYTES = MAX_ENTITIES * MAX_ENTITY_BYTES;
    /// Edits Undo can revert; the oldest is dropped when another is committed.
    static constexpr foundation::usize HISTORY_CAPACITY = 32;
    /// A property transaction or the revision of a grid edit in World history.
    struct Change final
    {
        QVector<WorldPropertyChange> Properties;
        /// Nonzero for a patch in the active voxel session. Never serialized into the World.
        foundation::uint64 VoxelRevision = 0;
    };
    using History = DocumentHistory<QJsonObject, HISTORY_CAPACITY, Change>;
    /// Largest world schema accepted from a project or the built-in adapter.
    static constexpr foundation::int64 MAX_SCHEMA_BYTES = 65536;
    [[nodiscard]] bool LoadSchema(const QByteArray& bytes, QString& outError, const QString& projectRoot = {});
    /// Extend only the effective schema. Does not replace the current World or its history.
    [[nodiscard]] bool AddProjectTag(const QString& id, QString& outError);
    [[nodiscard]] LUDUS_INLINE const QStringList& GetProjectTags() const noexcept
    {
        return mProjectTags;
    }
    [[nodiscard]] bool Load(const QByteArray& bytes, QString& error);
    [[nodiscard]] bool New(QString& error);
    void Clear();
    /// Name the directory that files a World refers to are relative to: the one that holds, or will hold, its file.
    /// Not part of the document; copies keep it.
    LUDUS_INLINE void SetDirectory(const QString& directory)
    {
        mDirectory = directory;
    }
    /// Directory passed to SetDirectory; empty for a World without a file.
    [[nodiscard]] LUDUS_INLINE const QString& GetDirectory() const noexcept
    {
        return mDirectory;
    }
    [[nodiscard]] bool Loaded() const noexcept
    {
        return Loaded_;
    }
    [[nodiscard]] bool HasSchema() const noexcept
    {
        return Schema_.isEmpty() == false;
    }
    [[nodiscard]] bool Dirty() const noexcept
    {
        return Loaded_ && Draft_ != Saved_;
    }
    [[nodiscard]] bool CanUndo() const noexcept
    {
        return mHistory.CanUndo();
    }
    [[nodiscard]] bool CanRedo() const noexcept
    {
        return mHistory.CanRedo();
    }
    [[nodiscard]] bool Undo() noexcept;
    [[nodiscard]] bool Redo() noexcept;
    /// Stage and publish an entire history jump, including any field-value changes.
    /// A jump across grid edits requires the workspace to replay the returned revisions in order.
    [[nodiscard]] bool JumpToHistory(foundation::usize cursor,
                                     QVector<foundation::uint64>* outVoxelRevisionsOrNull = nullptr) noexcept;
    [[nodiscard]] bool RecordVoxelEdit(foundation::uint64 revision) noexcept;
    void DetachVoxelHistory() noexcept;
    /// Prepare on the owner thread, leaving the accepted World, draft edits and previous plan intact on failure.
    [[nodiscard]] bool PrepareProperties(const QVector<WorldPropertyEdit>& edits,
                                         PreparedWorldProperties& outPlan,
                                         QString& outError) const;
    /// Publish a prepared plan once, if its owner and revision still match. Failure preserves the plan.
    [[nodiscard]] bool CommitProperties(PreparedWorldProperties& inoutPlan, QString& outError);
    /// Display path through scene parents with the stable object key.
    [[nodiscard]] QString GetQualifiedEntityName(const QString& key) const;
    /// The undo history with its command names, for presentation.
    [[nodiscard]] LUDUS_INLINE const History& GetHistory() const noexcept
    {
        return mHistory;
    }
    [[nodiscard]] const QJsonObject& Draft() const noexcept
    {
        return Draft_;
    }
    /// Last accepted saved snapshot, retained independently of the current history cursor.
    [[nodiscard]] LUDUS_INLINE const QJsonObject& GetSaved() const noexcept
    {
        return Saved_;
    }
    [[nodiscard]] const QJsonObject& Schema() const noexcept
    {
        return Schema_;
    }
    /// Whether this document uses the exact bundled schema, including its optional extensions.
    [[nodiscard]] LUDUS_INLINE bool HasBuiltInSchema() const noexcept
    {
        return mIsBuiltInSchema;
    }
    /// Whether this document uses the bundled default schema with terrain authoring enabled.
    [[nodiscard]] LUDUS_INLINE bool HasBuiltInTerrain() const noexcept
    {
        return mIsBuiltInSchema;
    }
    /// Whether this document uses the bundled default schema with aperture authoring enabled
    /// (the `aperture` component, internal/world_aperture.h).
    [[nodiscard]] LUDUS_INLINE bool HasBuiltInAperture() const noexcept
    {
        return mIsBuiltInSchema;
    }
    /// True when the open World is a version-2 record with a document AssetId and entity UUIDs.
    [[nodiscard]] bool HasUuidRecords() const;
    /// Key naming `entity` in this API and in entity-typed properties: its version-2 `uuid` or version-1 `id`.
    [[nodiscard]] QString GetEntityKey(const QJsonObject& entity) const;
    /// Readable scoped label of `entity`: its version-2 `label` or version-1 `id`.
    [[nodiscard]] QString GetEntityLabel(const QJsonObject& entity) const;
    /// MakeChoiceNames over the names and labels of `entities`, in the same order. An unnamed entity shows its label.
    [[nodiscard]] QStringList GetEntityChoiceNames(const QList<QJsonObject>& entities) const;
    /// Key of the entity labelled `label`, or empty when no entity has that label.
    [[nodiscard]] QString FindEntityKey(const QString& label) const;
    [[nodiscard]] QJsonObject Component(const QString& id) const;
    [[nodiscard]] QJsonObject Entity(const QString& id) const;
    /// New entity keys are minted from `entropy` (see internal/editor_identity.h).
    /// A version-2 entity receives a fresh SourceObjectId, checked against every
    /// identity of the World, and a unique label derived from its name. When the
    /// source is unavailable, or every candidate collides, the draft, history and
    /// `outId` stay unchanged and `outError` explains the failure; there is no
    /// fallback source. Initial components replace required defaults and validate
    /// atomically with creation; unknown components/fields reject the entire edit.
    /// Duplication points the copy's self-references at the copy.
    /// @param commandName Undo history name with static storage duration, such as "Add Sun".
    [[nodiscard]] bool CreateEntity(const foundation::identity::EntropySource& entropy,
                                    QString& outError,
                                    const QString& name,
                                    QString& outId,
                                    const QJsonObject& initialComponents = {},
                                    const char* commandName = "Create Entity");
    [[nodiscard]] bool DuplicateEntity(const foundation::identity::EntropySource& entropy,
                                       QString& outError,
                                       const QString& source,
                                       QString& outId);
    /// Bind built-in primitives or hinges to a rigid hinge, or detach with an empty key.
    /// Rebase the entire selection in one history entry, preserving World poses or rejecting the edit.
    [[nodiscard]] bool SetTransformParent(const QStringList& keys, const QString& parent, QString& outError);
    [[nodiscard]] bool CanParentTransform(const QJsonObject& entity) const;
    [[nodiscard]] bool IsTransformHinge(const QJsonObject& entity) const;
    /// Imported scene or built-in Transform parent key. Empty at the World root.
    [[nodiscard]] QString GetHierarchyParent(const QJsonObject& entity) const;
    /// Resolve an accepted transform-only hinge chain. An empty key gives identity.
    [[nodiscard]] foundation::math::TransformTRS GetHingeToWorld(QString key) const;
    /// Placement of an entity whose transform component the World's preview descriptor names.
    /// @param binding The descriptor's transform binding: its `component` and semantic `properties` names.
    /// @param components The entity's component values.
    /// @return Position, rotation, scale and an identity basis, or an empty object when either input has none.
    [[nodiscard]] static QJsonObject MakeBoundPlacement(const QJsonObject& binding, const QJsonObject& components);
    /// Local gizmo and sequence placement for a scene slot, built-in primitive or hinge.
    [[nodiscard]] QJsonObject GetObjectPlacement(const QJsonObject& entity) const;
    [[nodiscard]] static QJsonArray MakeGizmoDegrees(foundation::math::Quaternion rotationMesh);
    /// Duplicate a group as one undo step, remapping references within the copied group.
    /// Failure preserves the document, history and outIds, including entropy/capacity failure.
    [[nodiscard]] bool DuplicateEntities(const foundation::identity::EntropySource& entropy,
                                         const QStringList& sources,
                                         QStringList& outIds,
                                         QString& outError);
    /// Remove a group as one undo step. Surviving references reject the entire edit.
    [[nodiscard]] bool RemoveEntities(const QStringList& ids, QString& outError);
    [[nodiscard]] bool RemoveEntity(const QString& id, QString& error);
    // Renaming changes only the display name; the label and UUID are preserved.
    [[nodiscard]] bool RenameEntity(const QString& id, QString& error, const QString& name);
    [[nodiscard]] bool Attach(const QString& entity, QString& outError, const QString& component);
    /// Attach defaults to every selected entity as one undoable edit. Failure preserves the World.
    [[nodiscard]] bool AttachToEntities(const QStringList& ids, QString& outError, const QString& component);
    [[nodiscard]] bool Detach(const QString& entity, QString& error, const QString& component);
    // Apply one inspector transaction, including the display name. Outputs and
    // history remain unchanged on failure. Unknown fields are rejected.
    /// @param commandNameOrNull Undo history name with static storage duration, such as "Move Entity". Null
    /// names the edit "Rename Entity" when only the display name changes, otherwise "Edit Properties".
    [[nodiscard]] bool Edit(const QString& entity,
                            const QJsonObject& components,
                            const QString& name,
                            QString& error,
                            const QJsonObject* sceneOrNull = nullptr,
                            const char* commandNameOrNull = nullptr);
    // Import is one history transaction. Cooked object IDs become entity IDs.
    // Version-2 records do not support the scene extension yet and are refused.
    /// @param generatedEntities Complete authored entity records the import adds beside the cooked
    /// objects in the same transaction, such as MakeImportedApertures' apertures. A record whose ID
    /// an entity already has is skipped, so a reimport keeps that entity and its edits.
    /// @param importPlan SceneCook's import_plan for a glTF source, or empty. It refreshes the mesh, material and
    /// source record of the entities it matched, hidden ones included, and adds the components the source declares;
    /// see ApplyImportPlan.
    [[nodiscard]] bool ImportScene(const QJsonObject& level,
                                   QString& outError,
                                   const QJsonArray& generatedEntities = {},
                                   const QJsonObject& importPlan = {});
    [[nodiscard]] QJsonObject SceneLevel() const;
    /// Level objects of the hidden instances that SceneLevel() leaves out, so an import can match them too.
    [[nodiscard]] QJsonArray GetHiddenSceneObjects() const;
    /// Map all current and future slots of a logical source material in one World history entry.
    [[nodiscard]] bool MapSceneMaterial(const QString& source, const QString& replacement, QString& outError);
    /// Create or replace the material that stands in for an imported material in every current and future slot that
    /// resolves to it (`scene.material_definitions`), as one World history entry ("Create Material", or "Edit Created
    /// Material" when one exists). An equal definition adds no history.
    /// @param source Imported material resource ID; it must not also be a mapping source.
    /// @param definition A created material that ValidateCreatedMaterial accepts.
    /// @param outError On failure the reason; the draft and history are unchanged.
    /// @return Whether the World holds the definition.
    [[nodiscard]] bool DefineSceneMaterial(const QString& source, const QJsonObject& definition, QString& outError);
    /// The created material standing in for this imported material resource ID, or an empty object.
    [[nodiscard]] QJsonObject GetSceneMaterialDefinition(const QString& material) const;
    /// Resolve an imported slot's inherited material through the World repair mapping.
    [[nodiscard]] QString GetInheritedMaterialId(const QJsonObject& placement) const;
    /// Get the material resource bound by a World or cooked level placement.
    /// Explicit project BRDF bindings take precedence over the level's imported-material mappings.
    [[nodiscard]] static QString GetMaterialResourceId(const QJsonObject& placement, const QJsonObject& level);
    [[nodiscard]] QString GetMaterialResourceId(const QJsonObject& placement) const;
    /// Shared parameters of this resolved material, or an empty object for imported defaults.
    [[nodiscard]] QJsonObject GetSharedCoating(const QString& material) const;
    /// Set the World-owned instance shared by inherited slots of this material as one undo step.
    [[nodiscard]] bool SetSharedCoating(const QString& material, const QJsonObject& coating, QString& outError);
    /// Replace the scene level's start view (`scene.camera`: eye, target, up, fov and physical) as one undo
    /// step. Fails without a scene level or when the World's validation rejects the camera;
    /// failure preserves the draft and history, and an unchanged camera adds no history.
    /// @param commandName Static text naming the step in Undo.
    [[nodiscard]] bool
    SetSceneStartView(const QJsonObject& camera, QString& outError, const char* commandName = "Set Start View");
    /// Imported light sources this World switches off (the root `disabled_lights` list), in
    /// canonical order. Empty for Worlds without a scene level or without disabled sources.
    [[nodiscard]] LightSwitchSet GetLightSwitches() const;
    /// Enabled state to write to one authored light entity's bound `enabled` property.
    struct WorldLightEnable final
    {
        QString EntityKey;
        bool IsEnabled = true;
    };
    /// Replace the switched-off imported light sources and the enabled state of authored light
    /// entities as one undo step (one light switch, Solo or Enable all). An empty set removes
    /// `disabled_lights`, so a World without switches keeps its earlier bytes.
    /// @param switches Imported sources to switch off; nonempty only with a scene level, and at most
    /// GetMaxDisabledLightSources().
    /// @param lightBinding The World's light binding ({component, properties}, RenderScene::LightBinding);
    /// read only when worldLights is nonempty.
    /// @param worldLights Authored light entities whose bound `enabled` property is written.
    /// @param outError Why the edit was refused. Failure (no scene, unknown entity, an entity without the
    /// bound component, or World validation) preserves the draft and history; an unchanged World adds no
    /// history.
    [[nodiscard]] bool SetLightSwitches(const LightSwitchSet& switches,
                                        const QJsonObject& lightBinding,
                                        const QVector<WorldLightEnable>& worldLights,
                                        QString& outError);
    /// @brief Replace or remove the World's named map areas (WORLD_MAP_AREAS, internal/world_map.h) as one undoable
    ///        step.
    /// @param member WriteWorldMapAreas output; an undefined value removes the member.
    /// @param outError Why the edit was refused and how to repair it. Failure preserves the draft and history; an
    /// unchanged member adds no history.
    /// @param commandName Undo history name with static storage duration, such as "Add Map Area".
    [[nodiscard]] bool SetMapAreas(const QJsonValue& member, QString& outError, const char* commandName);
    /// Replace the World's ambience zones (WORLD_AMBIENCE_ZONES) in one undoable "Edit Ambience Zones" step.
    /// @param member A member from TryWriteWorldAmbienceZones, or an empty object to remove the zones.
    /// @param outError Why the edit was refused, naming the zone and its repair. Failure preserves the draft and
    /// history; an unchanged member adds no history.
    [[nodiscard]] bool SetAmbienceZones(const QJsonObject& member, QString& outError);
    /// Replace or remove the World's authored climate (WORLD_CLIMATE) in one undoable "Edit Climate" step.
    /// The edit's revisions are assigned by ReviseWorldClimate, and the cooker validates the result, so a
    /// committed climate always cooks for Play.
    /// @param climate The new member, or an undefined value to remove the World's climate.
    /// @param outError Why the edit was refused, naming the failing record and its repair. Failure preserves
    /// the draft and history; an unchanged climate adds no history.
    /// @param shouldRemoveWeatherStart Also remove the starting weather in the same step, for a climate it does not fit
    /// (CanKeepWeatherStart).
    [[nodiscard]] bool SetClimate(const QJsonValue& climate, QString& outError, bool shouldRemoveWeatherStart = false);
    /// Commit validated rain controls independently of the climate and starting weather.
    [[nodiscard]] bool SetRain(const QJsonObject& settings, QString& outError);
    /// Whether the World's starting weather, if any, still names a preset and region of climate.
    [[nodiscard]] bool CanKeepWeatherStart(const QJsonValue& climate) const;
    /// Start Play in an environment, as one undoable "Set Starting Environment" step: its weather, and its date and
    /// time when the World has Earth lights. The state's camera and name are not applied.
    /// @param outError Why the edit was refused. Failure preserves the draft and history; an unchanged World adds none.
    [[nodiscard]] bool SetEnvironmentStart(const WorldEnvironmentState& state, QString& outError);
    /// Start Play at tick 0 of the climate's schedules again, as one undoable step. The date and time stay.
    [[nodiscard]] bool ClearWeatherStart(QString& outError);
    /// Replace the World's saved environment comparison as one undoable step; an empty one removes the member.
    /// @param commandName Undo history name with static storage duration, such as "Save Comparison State".
    [[nodiscard]] bool
    SetEnvironmentComparison(const WorldEnvironmentComparison& comparison, QString& outError, const char* commandName);
    /// @brief Replace or remove a World-demo World's saved scatter generation (WORLD_SCATTER_GENERATION) in one
    ///        undoable "Edit Scatter" step.
    ///
    /// The registered WorldDemoSupport validates the member with the sample game's own reader, so a committed record
    /// always reads in the game; without the sample the edit is refused. See
    /// docs/architecture/procedural-content-generation.md#p1-staged-scatter-generation.
    /// @param member The new member, or an undefined value to remove it.
    /// @param outError Why the edit was refused and how to repair it. Failure preserves the draft and history; an
    /// unchanged member adds no history.
    [[nodiscard]] bool SetScatterGeneration(const QJsonValue& member, QString& outError);
    [[nodiscard]] QJsonObject ScenePlacement(const QJsonObject& entity) const;
    /// Mesh-to-parent transform of a scene placement (basis, then Euler-degree rotation Rz*Ry*Rx and scale,
    /// then position), in float32. SceneLevel stores this basis with the authored position, and the viewport
    /// gizmo composes it with the parent's cooked transform; for an object without a parent it equals the
    /// cooked object transform bit for bit. A parent composes in float64 when cooked, so a child may differ
    /// from the gizmo's float32 composition in its last bits.
    /// @param placement ScenePlacement() fields: basis (nine numbers), position, rotation and scale (three each).
    [[nodiscard]] static foundation::math::Affine3 MakeSceneMeshToParent(const QJsonObject& placement) noexcept;
    [[nodiscard]] static foundation::math::Quaternion MakeScenePlacementRotation(const QJsonArray& degrees) noexcept;
    [[nodiscard]] static foundation::math::Affine3
    MakeSceneMeshToParent(const QJsonObject& placement, foundation::math::Quaternion rotationMesh) noexcept;
    /// The draft with every scene instance's position, rotation and scale removed, including
    /// values held by the schema's scene_transform component binding. Two drafts that compare
    /// equal here differ at most in scene placement, which SceneLevel turns into object transforms.
    [[nodiscard]] QJsonObject MakeDraftWithoutScenePlacements() const;
    [[nodiscard]] bool
    Validate(const QJsonObject& candidate, QString& outError, QString* outInvalidEntityOrNull = nullptr) const;
    /// Local evaluations retained with the last accepted construction edit. Always match the full construction.
    [[nodiscard]] LUDUS_INLINE const WorldPlanarScreens& GetPlanarScreens() const noexcept
    {
        return mPlanarScreens;
    }
    [[nodiscard]] QByteArray Encode() const;
    // Restored candidates must keep the open World's version and document identity.
    /// @param name Undo history name with static storage duration, such as "Paint Terrain".
    [[nodiscard]] bool Restore(const QJsonObject& candidate, QString& outError, const char* name)
    {
        return commit(candidate, outError, name);
    }
    void AcknowledgeSave();
    /// Accept `saved` as what the World file holds without changing the draft or its history, such as an outside
    /// revision the author chose to replace. An empty object keeps the document dirty until AcknowledgeSave.
    void AdoptSaved(const QJsonObject& saved);
    void Discard();
    [[nodiscard]] static bool
    ParseValue(const QJsonObject& property, const QString& text, QJsonValue& value, QString& error);

private:
    [[nodiscard]] bool validateCandidate(const QJsonObject& candidate,
                                         QString& outError,
                                         QString* outInvalidEntityOrNull,
                                         WorldPlanarScreens* outScreensOrNull) const;
    WorldPlanarScreens mPlanarScreens;
    [[nodiscard]] bool
    validateTransformParents(const QJsonArray& entities, const QString& keyMember, QString& outError) const;
    [[nodiscard]] bool commit(const QJsonObject& candidate, QString& outError, const char* name);
    [[nodiscard]] bool replaceEntity(const QJsonObject& entity, QString& outError, const char* name);
    [[nodiscard]] bool stageProperties(const QJsonObject& current,
                                       const QVector<WorldPropertyChange>& changes,
                                       bool isUndo,
                                       QJsonObject& outCandidate,
                                       QString& outError) const;
    QSharedPointer<const WorldPropertySession> mPropertySession;
    QString mDirectory;
    QStringList mProjectTags;
    QJsonObject Schema_;
    QJsonObject Draft_;
    QJsonObject Saved_;
    History mHistory;
    bool Loaded_ = false;
    bool mIsBuiltInSchema = false;
};
} // namespace ludus::editor
