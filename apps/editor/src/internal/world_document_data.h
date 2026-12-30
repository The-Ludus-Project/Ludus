#pragma once

#include "internal/world_data_world.h"

#include <ludus/foundation/base/core.h>

#include <QSharedPointer>

namespace ludus::editor
{
class WorldDocument;
class WorldWorkspace;

/// The World as World Data reads it: the document, or the uncommitted draft that the viewport shows. It borrows the
/// document and workspace, which outlive it.
class WorldDocumentData final : public WorldDataWorld
{
public:
    /// @param workspaceOrNull Its viewport names the transform component of a project schema. The built-in schema needs
    /// none.
    explicit WorldDocumentData(const WorldDocument& document, WorldWorkspace* workspaceOrNull = nullptr) noexcept
        : mDocument(document), mWorkspaceOrNull(workspaceOrNull)
    {
    }
    /// Read the document again after its draft changed. An unchanged one keeps the World of the shown scene.
    void FollowDocument();
    /// Read the World state of the scene that the viewport now draws.
    /// @param world RenderScene::SourceWorld, or null for a viewport without a scene.
    void FollowScene(const QSharedPointer<const WorldDocument>& world);
    /// Whether the records of this World match a scene.
    /// @param world RenderScene::SourceWorld. Null matches every World, because it draws none.
    [[nodiscard]] bool IsShownBy(const QSharedPointer<const WorldDocument>& world) const;
    /// World state that is read now.
    [[nodiscard]] const WorldDocument& GetDocument() const noexcept;
    /// Component and property names of an analytic surface, or empty while no scene names them.
    [[nodiscard]] QJsonObject GetAnalyticSurfaceBinding() const;

    [[nodiscard]] const QJsonObject& GetDraft() const override;
    [[nodiscard]] const QJsonObject& GetSchema() const override;
    [[nodiscard]] QString GetEntityKey(const QJsonObject& entity) const override;
    [[nodiscard]] QString GetEntityName(const QString& key) const override;
    [[nodiscard]] QString GetParent(const QJsonObject& entity) const override;
    [[nodiscard]] WorldDataPlacement ReadPlacement(const QJsonObject& entity,
                                                   foundation::math::Affine3& outPlacement) const override;

private:
    const WorldDocument& mDocument;
    WorldWorkspace* mWorkspaceOrNull;
    /// Null while the document itself is read.
    QSharedPointer<const WorldDocument> mSceneWorld;
    /// Document draft at the last FollowDocument.
    QJsonObject mDocumentDraft;
};
} // namespace ludus::editor
