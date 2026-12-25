#pragma once

// Translates a built-in World document into the input of Ludus::WorldCellCook: which entities are spatial, their
// bounds, what they refer to and which cooked assets they use.

#include <ludus/content/scene_cook/scene_cook.h>
#include <ludus/content/world_cell_cook/world_cell_cook.h>

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>

#include <string_view>

namespace ludus::editor
{
class WorldDocument;

/// Owns the strings and tables of one cook input, which borrows from it; therefore it is neither copied nor moved.
class WorldCellSources final
{
public:
    WorldCellSources() = default;
    WorldCellSources(const WorldCellSources&) = delete;
    WorldCellSources& operator=(const WorldCellSources&) = delete;

    /// @brief Read a World that uses the built-in schema.
    /// @return False with outError naming the entity or asset to repair. Call once per object.
    [[nodiscard]] bool TryCollect(const QString& root,
                                  const QString& relativeWorld,
                                  const WorldDocument& world,
                                  const content::scene_cook::Cancellation* cancelOrNull,
                                  QString& outError);

    /// The cook input; borrows from this object, which must outlive its use.
    [[nodiscard]] content::world_cell_cook::WorldCellCookInput GetInput() const;
    /// Entity key of an input object, or the import's resource ID.
    [[nodiscard]] QString GetObjectKey(qsizetype index) const;
    /// Why the cook refused the World, for people: the entities of its first problems and their repairs.
    [[nodiscard]] QString DescribeProblems(const content::world_cell_cook::WorldCellCookReport& report,
                                           const WorldDocument& world) const;

private:
    struct Reference final
    {
        QString Relation;
        QString Target;
        content::world_cells::WorldCellReferenceKind Kind = content::world_cells::WorldCellReferenceKind::Required;
    };
    struct ObjectSource final
    {
        QString Key;
        content::world_cell_cook::WorldCellObjectScope Scope = content::world_cell_cook::WorldCellObjectScope::Spatial;
        foundation::math::Vector3d Pivot{};
        foundation::math::Vector3d Minimum{};
        foundation::math::Vector3d Maximum{};
        content::Digest SourceDigest{};
        QList<Reference> References;
        /// Asset ID to level.
        QHash<QString, content::world_cells::WorldCellDependencyLevel> Dependencies;
        /// Views of References and Dependencies, filled last.
        QList<content::world_cell_cook::WorldCellReferenceInput> ReferenceInputs;
        QList<content::world_cell_cook::WorldCellDependencyInput> DependencyInputs;
    };

    void collectReferences(const WorldDocument& world, const QJsonObject& entity, ObjectSource& inoutObject) const;
    [[nodiscard]] QString describeBrokenReferences(const WorldDocument& world) const;
    [[nodiscard]] bool tryReadCatalog(const QString& root, const QHash<QString, QString>& artifacts, QString& outError);
    void addDependency(const QString& asset,
                       content::world_cells::WorldCellDependencyLevel level,
                       ObjectSource& inoutObject) const;
    void collectEntityAssets(const WorldDocument& world, const QJsonObject& entity, ObjectSource& inoutObject) const;
    void collectImports(const WorldDocument& world);
    void bindInputs();
    [[nodiscard]] std::string_view holdText(const QString& text);

    QString mWorldId;
    content::Digest mSettingsDigest{};
    QList<ObjectSource> mObjects;
    /// Catalog records of the resources the composed scene used, by resource ID.
    QHash<QString, QJsonObject> mCatalog;
    /// UTF-8 storage of every borrowed string.
    QList<QByteArray> mTexts;
    std::string_view mWorldIdText;
    QList<content::world_cell_cook::WorldCellObjectInput> mObjectInputs;
    QList<content::world_cell_cook::WorldCellAssetInput> mAssetInputs;
};
} // namespace ludus::editor
