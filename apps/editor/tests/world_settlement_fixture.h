#pragma once

#include <ludus/foundation/base/types.h>

#include <QJsonObject>

namespace ludus::editor
{
class WorldDocument;
namespace tests
{
/// Two districts on each side of a flat valley, with a landmark in the western farm district.
[[nodiscard]] QJsonObject MakeSettlementRecipe(const WorldDocument& world, foundation::int32 elevationMetres = 0);
} // namespace tests
} // namespace ludus::editor
