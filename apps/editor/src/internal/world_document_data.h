#pragma once

#include "internal/world_data_world.h"

#include <ludus/foundation/base/core.h>

namespace ludus::editor
{
class WorldDocument;
class WorldWorkspace;

/// The World document as World Data reads it. It borrows the document and workspace, which outlive it.
class WorldDocumentData final : public WorldDataWorld
{
public:
    /// @param workspaceOrNull Its viewport names the transform component of a project schema. The built-in schema needs
    /// none.
    explicit WorldDocumentData(const WorldDocument& document, WorldWorkspace* workspaceOrNull = nullptr) noexcept
        : mDocument(document), mWorkspaceOrNull(workspaceOrNull)
    {
    }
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
};
} // namespace ludus::editor
