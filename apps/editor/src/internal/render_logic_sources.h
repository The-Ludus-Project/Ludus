#pragma once

// World, camera and Graph-setting inputs of the live variables and events (RV3): the current field values that
// variables follow and the committed changes that events watch. Reads JSON drafts only.

#include <ludus/foundation/base/types.h>

#include <QByteArray>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

namespace ludus::editor
{
/// A variable that follows one field of a World object.
struct RenderLogicField final
{
    QString Variable;
    QString Entity;
    QString Component;
    QString Field;

    [[nodiscard]] bool operator==(const RenderLogicField& other) const = default;
};

/// Read the field links of describe-scripts' `logic` slots.
[[nodiscard]] QVector<RenderLogicField> ReadRenderLogicFields(const QJsonObject& logic);
/// Key of a World entity: its version-2 UUID or version-1 ID.
[[nodiscard]] QString GetRenderLogicEntityKey(const QJsonObject& entity);
/// Name shown for an entity, falling back to its key.
[[nodiscard]] QString GetRenderLogicEntityName(const QJsonObject& entity);
/// One number or switch of a World entity that a variable can follow or an event can watch.
struct RenderLogicEntityField final
{
    QString Component;
    QString Field;
    foundation::float64 Value = 0;
    bool IsSwitch = false;
};
/// Entities with their key and name, in document order.
[[nodiscard]] QVector<QJsonObject> GetRenderLogicEntities(const QJsonObject& world);
/// Scalar component fields of an entity. Imported slots of older Worlds have none.
[[nodiscard]] QVector<RenderLogicEntityField> GetRenderLogicEntityFields(const QJsonObject& entity);
/// Readable watched source, such as "Sun · light.intensity" or "Any light · Membership".
/// @param world World draft that names the entities; an unknown entity shows its key.
[[nodiscard]] QString DescribeRenderLogicChannel(const QString& channel, const QJsonObject& world);

/// Follows the World draft and Graph settings of one activation. GUI thread only.
class RenderLogicSources final
{
public:
    /// Forget every observed value, for another activation.
    void Reset();
    /// Follow these links and watched channels. A channel that was not watched before reports no change.
    void Follow(const QVector<RenderLogicField>& fields, const QStringList& channels);
    /// Use the newest drafts.
    /// @param world The outer World document; empty for a scene, whose links use their defaults.
    /// @param settings Current Graph settings by qualified operation and name, `<operation>.<name>`.
    /// @return Changed channels with a readable cause. Unchanged content reports nothing, so a World edit that no
    /// variable or event uses starts no work.
    [[nodiscard]] QMap<QString, QString> Update(const QJsonObject& world, const QMap<QString, QByteArray>& settings);
    /// Values of the links that the World has now, by variable ID.
    [[nodiscard]] const QMap<QString, foundation::float64>& GetValues() const noexcept
    {
        return mValues;
    }
    /// Readable origin of each link, by variable ID.
    [[nodiscard]] const QMap<QString, QString>& GetOrigins() const noexcept
    {
        return mOrigins;
    }

private:
    void readFields();
    [[nodiscard]] QByteArray getContent(const QString& channel, const QMap<QString, QByteArray>& settings) const;

    QVector<RenderLogicField> mFields;
    QStringList mChannels;
    QJsonObject mWorld;
    QMap<QString, QByteArray> mContents;
    QMap<QString, foundation::float64> mValues;
    QMap<QString, QString> mOrigins;
};
} // namespace ludus::editor
