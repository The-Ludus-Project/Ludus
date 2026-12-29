#pragma once

#include <ludus/foundation/base/types.h>

#include <QJsonObject>
#include <QList>
#include <QString>

namespace ludus::editor
{
enum class StripMode : foundation::uint8
{
    Operands,
    Result,
    Transform,
    Draw
};

/// Workspace selection only. Never serialized or submitted to visibility.
struct StripSelection final
{
    foundation::int32 Id = 0;
    bool IsIndependent = false;
    StripMode Mode = StripMode::Operands;
    QString BoundaryKey;
};

struct ScreenBoundary final
{
    foundation::float64 U = 0;
    bool IsPositive = false;
    QString Owners;
    foundation::int32 Strip = 0;
};

struct ScreenGuides final
{
    QList<ScreenBoundary> Lines;
    foundation::int32 Strip = 0;
    foundation::int32 Array = 0;
    foundation::float64 Centre = 0;
    foundation::float64 Width = 0;
    foundation::float64 Pitch = 0;
    foundation::int32 Count = 1;
    bool IsCentred = true;
};

enum class StripAction : foundation::uint8
{
    AddArray,
    Duplicate,
    Remove,
    Earlier,
    Later,
    Toggle
};

[[nodiscard]] QJsonObject MakeStripScreen(bool isCutter);
[[nodiscard]] QJsonObject GetScreenNode(const QJsonObject& screen, foundation::int32 id);
void ReplaceScreenNode(QJsonObject& inoutScreen, const QJsonObject& node);
[[nodiscard]] ScreenGuides GetScreenGuides(const QJsonObject& screen, foundation::int32 selected);
/// Derive a candidate. The World validates it before changing history.
[[nodiscard]] bool
EditScreenNodes(QJsonObject& inoutScreen, foundation::int32& inoutId, StripAction action, QString& outError);
} // namespace ludus::editor
