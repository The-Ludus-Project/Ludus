#pragma once

// The open World as World Data reads it (WD6): authored records, their schema and placements. The World workspace
// supplies WorldDocumentData; the World Data library and its tests need no World workspace.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/transform.hpp>

#include <QJsonObject>
#include <QString>

namespace ludus::editor
{
/// Space of a placement that WorldDataWorld reads.
enum class WorldDataPlacement : foundation::uint8
{
    None,     ///< The entity has no placement.
    InParent, ///< Compose it with the placement of GetParent.
    InWorld,
};

/// Read-only World draft. GUI thread only.
class WorldDataWorld
{
public:
    WorldDataWorld() = default;
    WorldDataWorld(const WorldDataWorld&) = delete;
    WorldDataWorld& operator=(const WorldDataWorld&) = delete;
    virtual ~WorldDataWorld() = default;

    /// Authored World record with its `entities`.
    [[nodiscard]] virtual const QJsonObject& GetDraft() const = 0;
    [[nodiscard]] virtual const QJsonObject& GetSchema() const = 0;
    /// Stable key of an entity record.
    [[nodiscard]] virtual QString GetEntityKey(const QJsonObject& entity) const = 0;
    /// Display path of an entity key, or empty when the World has no such entity.
    [[nodiscard]] virtual QString GetEntityName(const QString& key) const = 0;
    /// Key of the hierarchy parent, or empty at the World root.
    [[nodiscard]] virtual QString GetParent(const QJsonObject& entity) const = 0;
    /// Read the authored placement of an entity record. outPlacement is written only when it has one.
    [[nodiscard]] virtual WorldDataPlacement ReadPlacement(const QJsonObject& entity,
                                                           foundation::math::Affine3& outPlacement) const = 0;
};
} // namespace ludus::editor
