#pragma once

#include <ludus/content/scene_cook/scene_cook.h>

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
class WorldDocument;
struct RenderScene;

/// An entity component that the built-in Raster player leaves out of Play: preparation drops it, and the game shows
/// the World without it. The World itself keeps it.
struct RasterPlayOmission final
{
    /// The entity's key.
    QString Entity;
    /// The entity's display name; empty when it has none.
    QString EntityName;
    /// The component ID, such as `luminaire`.
    QString Component;
    /// The component's label in the World schema, such as **Luminaire**.
    QString ComponentLabel;
};

/// Collect, in document order, the components of world that the built-in Raster player does not draw or use, such
/// as a Luminaire's area light or a GI Probe Volume's baked indirect light. Preparation names the same components
/// in its warnings. GUI or worker thread.
[[nodiscard]] QList<RasterPlayOmission> CollectRasterPlayOmissions(const WorldDocument& world);

/// One or two sentences for Set Up Play and the Play notice: which components Engine Raster leaves out of worldName,
/// at most a few by name and a count for the rest, and that the World keeps them. Empty when omissions is empty.
[[nodiscard]] QString DescribeRasterPlayOmissions(const QString& worldName, const QList<RasterPlayOmission>& omissions);

/// Prepare an applied built-in World on a worker with its own frozen document copy.
/// Output is a compact UTF-8 manifest line followed by the exact, decoded LUSCN scene.
/// Cache and source verification read trusted local project inputs. Failure before commit
/// preserves the previously published snapshot. The caller serializes requests for a destination.
[[nodiscard]] bool PreparePlayableWorld(const QString& root,
                                        const QString& relativeWorld,
                                        const WorldDocument& world,
                                        const QString& renderer,
                                        const QString& destination,
                                        const content::scene_cook::Cancellation* cancelOrNull,
                                        QString& outError,
                                        QStringList* warningsOrNull = nullptr,
                                        const QByteArray& cookedBehaviorPackage = {});

/// Read a saved project World with its schema: the project's `authoring/world.schema.json`, or the bundled
/// default schema when the project has none. Reads only bounded files inside root. GUI or worker thread.
/// @return True with outWorld replaced; false with outWorld unchanged and outError naming the file to repair.
[[nodiscard]] bool
LoadSavedProjectWorld(const QString& root, const QString& relativeWorld, WorldDocument& outWorld, QString& outError);

/// Headless equivalent for a saved project World. All paths except relativeWorld are native.
[[nodiscard]] bool PrepareSavedPlayableWorld(const QString& root,
                                             const QString& relativeWorld,
                                             const QString& renderer,
                                             const QString& destination,
                                             QString& outError,
                                             QStringList* warningsOrNull = nullptr,
                                             const QByteArray& cookedBehaviorPackage = {});

/// Headless equivalent for an applied project World draft stored at draftPath. All paths except relativeWorld are
/// native. Refuses a symlink or oversized draft file.
[[nodiscard]] bool PrepareDraftPlayableWorld(const QString& root,
                                             const QString& relativeWorld,
                                             const QString& draftPath,
                                             const QString& renderer,
                                             const QString& destination,
                                             QString& outError,
                                             QStringList* warningsOrNull = nullptr,
                                             const QByteArray& cookedBehaviorPackage = {});

/// Compose a World's cooked render scene in memory, as ExportCookedWorldScene writes it: World extraction without
/// lighting composition, SceneCook import assembly and RenderScene::Merge. Reads only trusted local project inputs.
/// @param cameraOrNull When nonnull, a level `camera` object ({eye, target, up, fov}) that replaces the World's start
/// view in the cooked scene and the manifest; the document itself is never changed. A World without an imported scene
/// is composed from its authored entities only when a camera is given.
/// @param cancelOrNull Checked before and after import assembly; a cancelled request fails with outputs unchanged.
/// @return True with outBundle (LUSCN bytes) and outManifest (the export manifest) replaced; false with outError
/// naming the repair and every output unchanged. GUI or worker thread.
[[nodiscard]] bool ComposeCookedWorldScene(const QString& root,
                                           const WorldDocument& world,
                                           const QJsonObject* cameraOrNull,
                                           const content::scene_cook::Cancellation* cancelOrNull,
                                           QByteArray& outBundle,
                                           QJsonObject& outManifest,
                                           QString& outError,
                                           RenderScene* outSceneOrNull = nullptr);

/// Export a saved World's cooked render scene for an external installed-SDK consumer. It runs the same
/// Load(no lighting composition) -> AssembleImports -> RenderScene::Merge path as Play, but emits the
/// bare LUSCN bundle (the bytes resources::SceneDefinition::Decode consumes) to @p sceneDestination and
/// a sidecar manifest to @p manifestDestination. The manifest records the World and cooked-scene
/// SHA-256 digests, the cook dependency artifacts, the saved camera (eye/target/up/fov) and each
/// imported material slot's resolved scattering model, so a consumer can prove same-World parity. It
/// does not require a built-in schema, a Play spawn or entity ownership; it rejects an authored
/// atmosphere error the same way Play does. All paths are native. @p sceneDestination must end in
/// `.luscn`; @p manifestDestination in `.json`.
/// @param outSceneOrNull When nonnull, receives the composed render scene whose bundle was written, so
/// a caller can render exactly the exported packet; it is assigned only after both files are written.
[[nodiscard]] bool ExportCookedWorldScene(const QString& root,
                                          const WorldDocument& world,
                                          const QString& sceneDestination,
                                          const QString& manifestDestination,
                                          QString& outError,
                                          RenderScene* outSceneOrNull = nullptr);
} // namespace ludus::editor
