#pragma once

#include <ludus/foundation/base/types.h>

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1StringView>
#include <QSharedPointer>
#include <QString>
#include <QVector>

namespace ludus::editor
{
class WorldDocument;

/// Stable address within one open World. An empty element key targets the scalar or the order of a number list.
struct WorldPropertyAddress final
{
    QString Entity;
    QString Component;
    QString Property;
    QString Element;

    [[nodiscard]] bool operator==(const WorldPropertyAddress&) const = default;
};

struct WorldPropertyEdit final
{
    WorldPropertyAddress Address;
    /// Canonical scalar, keyed element value, or the complete list of keys in the intended order.
    QJsonValue Value;
};

/// An accepted or staged field change with owned values and the original display context.
struct WorldPropertyChange final
{
    WorldPropertyAddress Address;
    QJsonValue Before;
    QJsonValue After;
    QString ObjectName;
    QString FieldName;
    QString Unit;
    QJsonArray ObservedOrder;
};

struct WorldPropertySession final
{
};

/// An owner-thread plan; qualified names and values survive changes to the caller's draft input.
class PreparedWorldProperties final
{
public:
    [[nodiscard]] bool IsPrepared() const noexcept;

private:
    friend class WorldDocument;
    const WorldDocument* mOwnerOrNull = nullptr;
    QSharedPointer<const WorldPropertySession> mSession;
    foundation::uint64 mRevision = 0;
    QVector<WorldPropertyChange> mChanges;
    QJsonObject mCandidate;
};

inline constexpr qsizetype MAX_WORLD_NUMBER_LIST_ELEMENTS = 32;
inline constexpr QLatin1StringView WORLD_NUMBER_LIST_TYPE{"number_list"};
inline constexpr QLatin1StringView WORLD_NUMBER_LIST_KEY{"key"};
inline constexpr QLatin1StringView WORLD_NUMBER_LIST_VALUE{"value"};

[[nodiscard]] QJsonArray GetWorldNumberListOrder(const QJsonArray& elements);
[[nodiscard]] QJsonObject FindWorldProperty(const QJsonObject& component, const QString& id);
[[nodiscard]] QString GetWorldPropertyUnit(const QJsonObject& property, const QJsonObject& values);
[[nodiscard]] bool IsWorldPropertyActive(const QJsonObject& property, const QJsonObject& values);
} // namespace ludus::editor
