#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/gameplay/sequencer/binding.hpp>
#include <ludus/gameplay/sequencer/scene_extraction.hpp>

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QVector>

namespace ludus::editor
{
class WorldDocument;
struct RenderScene;
struct SequencePreviewSample;

/// Durable identity of the World a sequence was authored against, as sequence content stores it.
/// @return False when an entity key is not a valid identity for the World's record version.
[[nodiscard]] bool TryMakeSequenceObjectId(const QString& key, foundation::identity::SourceObjectId& outObject);

/// Bridges one revision of a World and its render scene to the portable sequence scene.
///
/// Capture freezes every placed entity as a catalog target with its authored parent-local transform, so sampling
/// never reads or writes the World. The same overrides that offline capture draws become preview transforms here.
class SequenceSceneAdapter final
{
public:
    /// Freeze a World revision. The objects of `scene` supply geometry offsets and drawn visibility.
    void Capture(const WorldDocument& world,
                 const RenderScene& scene,
                 const gameplay::sequencer::SequenceWorldReference& reference);

    /// Borrows this adapter's targets, which must stay alive and unchanged while the catalog is used.
    [[nodiscard]] gameplay::sequencer::SequenceSceneCatalog GetCatalog() const noexcept;
    /// Target of an entity key, or SEQUENCE_NO_INDEX.
    [[nodiscard]] foundation::usize FindTarget(const QString& key) const;
    [[nodiscard]] QString GetKey(foundation::usize targetIndex) const;
    /// Authored placement in WorldDocument::GetObjectPlacement's form.
    [[nodiscard]] const QJsonObject& GetPlacement(foundation::usize targetIndex) const;
    /// Compose an entity's parent frame at a sample.
    /// @param outIsAnimated Whether any ancestor's transform comes from an override.
    [[nodiscard]] foundation::math::Affine3
    MakeParentToWorld(foundation::usize targetIndex,
                      foundation::BorrowedView<const gameplay::sequencer::SequenceTargetOverride> overrides,
                      bool& outIsAnimated) const;

    /// Entities a preview could not show as sampled, for a message.
    struct PreviewLimits final
    {
        /// First sampled entity whose authored transform has no inverse, or empty.
        QString Collapsed;
        /// First entity the sequence shows although the World hides it, or empty.
        QString HiddenInWorld;
        /// First terrain the sequence moves away from its foliage, which stays hidden meanwhile, or empty.
        QString MovedFoliage;
    };
    /// Convert overrides to preview transforms and hidden objects. Camera members stay unchanged.
    /// Foliage is cooked in World space, so it is hidden while its terrain is hidden or away from its authored place.
    void MakePreview(foundation::BorrowedView<const gameplay::sequencer::SequenceTargetOverride> overrides,
                     SequencePreviewSample& inoutSample,
                     PreviewLimits& outLimits) const;
    /// Carry an uncommitted pose of one entity to its geometry and all descendants. Foliage follows as in MakePreview.
    /// @param currentToWorld The entity's sampled local-to-world transform already in `inoutSample`.
    void ApplyPose(foundation::usize targetIndex,
                   const foundation::math::Affine3& currentToWorld,
                   const foundation::math::Affine3& posedToWorld,
                   SequencePreviewSample& inoutSample) const;

private:
    struct PreviewGeometry final
    {
        QString Id;
        foundation::usize TargetIndex = 0;
        foundation::math::Affine3 MeshToWorld;
        /// Geometry offset inside the entity; identity when the scene places the mesh at the entity itself.
        foundation::math::Affine3 MeshToLocal;
        bool HasOffset = false;
        bool IsCollapsed = false;
    };
    /// Foliage part of a terrain that Capture found among the scene's objects.
    struct PreviewFoliage final
    {
        QString Id;
        QString TerrainId;
        foundation::math::Affine3 TerrainToWorld;
    };
    /// Hide each part whose terrain the sample hides or moves, and show the others.
    /// @return First terrain that moved, or empty.
    QString updateFoliage(SequencePreviewSample& inoutSample) const;
    [[nodiscard]] bool isInSubtree(foundation::usize targetIndex, foundation::usize rootIndex) const noexcept;

    gameplay::sequencer::SequenceWorldReference mWorld;
    QVector<gameplay::sequencer::SequenceSceneTarget> mTargets;
    QVector<QString> mKeys;
    /// Owns the text that legacy targets borrow.
    QVector<QByteArray> mLegacyKeys;
    QVector<QJsonObject> mPlacements;
    QVector<foundation::math::Affine3> mParentsToWorld;
    QHash<QString, foundation::usize> mIndices;
    QHash<foundation::usize, foundation::uint64> mLightSources;
    QVector<PreviewGeometry> mGeometry;
    QVector<PreviewFoliage> mFoliage;
};
} // namespace ludus::editor
