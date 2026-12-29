#include "internal/world_settlements.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <QJsonArray>
#include <QJsonValue>

namespace ludus::editor
{
namespace
{
using foundation::int32;
using foundation::usize;
constexpr QLatin1StringView SETTLEMENT("settlement");
constexpr qsizetype FIELD_COUNT = 8;
constexpr usize USE_COUNT = 6;
constexpr foundation::StaticArray<QLatin1StringView, USE_COUNT> USES{QLatin1StringView("Automatic"),
                                                                     QLatin1StringView("Cottage"),
                                                                     QLatin1StringView("Terrace"),
                                                                     QLatin1StringView("Farm"),
                                                                     QLatin1StringView("Green"),
                                                                     QLatin1StringView("Vacant")};

bool ReadUse(const QJsonValue& value, ParcelUse& outUse)
{
    for (usize index = 0; index < USE_COUNT; ++index)
    {
        if (value.toString() == USES[index])
        {
            outUse = static_cast<ParcelUse>(index);
            return true;
        }
    }
    return false;
}

bool ReadCentre(const QJsonValue& value, foundation::float32& outCoordinate)
{
    const foundation::float64 coordinate = value.toDouble();
    if (value.isDouble() == false || coordinate < -MAX_SETTLEMENT_CENTRE_METRES ||
        coordinate > MAX_SETTLEMENT_CENTRE_METRES)
    {
        return false;
    }
    outCoordinate = static_cast<foundation::float32>(coordinate);
    return true;
}
} // namespace

QString DescribeParcel(int32 number)
{
    const int32 slot = (number - 1) % PARCELS_PER_PAIR;
    return QStringLiteral("%1%2 %3")
        .arg(slot < 2 ? QStringLiteral("N") : QStringLiteral("S"),
             slot % 2 == 0 ? QStringLiteral("W") : QStringLiteral("E"))
        .arg(1 + (number - 1) / PARCELS_PER_PAIR);
}

QString DescribeUse(ParcelUse use)
{
    return QString(USES[static_cast<usize>(use)]);
}

bool ReadSettlement(const QJsonObject& place, SettlementSettings& outSettings)
{
    const QJsonObject saved = place.value(SETTLEMENT).toObject();
    SettlementSettings settings;
    settings.IsEnabled = true;
    settings.BlockPairs = saved.value(QStringLiteral("pairs")).toInt();
    settings.StreetRadius = saved.value(QStringLiteral("streetRadius")).toInt();
    settings.Homes = saved.value(QStringLiteral("homes")).toInt(-1);
    const QJsonArray pins = saved.value(QStringLiteral("pins")).toArray();
    if (saved.size() != FIELD_COUNT || pins.size() != MAX_SETTLEMENT_PARCELS || settings.BlockPairs < 1 ||
        settings.BlockPairs > MAX_BLOCK_PAIRS || settings.StreetRadius < MIN_STREET_RADIUS_METRES ||
        settings.StreetRadius > MAX_STREET_RADIUS_METRES || settings.Homes < 0 ||
        settings.Homes > MAX_SETTLEMENT_PARCELS ||
        ReadCentre(saved.value(QStringLiteral("x")), settings.CentreMesh.X) == false ||
        ReadCentre(saved.value(QStringLiteral("z")), settings.CentreMesh.Y) == false ||
        ReadUse(saved.value(QStringLiteral("north")), settings.North) == false ||
        settings.North == ParcelUse::Automatic ||
        ReadUse(saved.value(QStringLiteral("south")), settings.South) == false ||
        settings.South == ParcelUse::Automatic)
    {
        return false;
    }
    for (int32 index = 0; index < MAX_SETTLEMENT_PARCELS; ++index)
    {
        if (ReadUse(pins[index], settings.Pins[static_cast<usize>(index)]) == false)
        {
            return false;
        }
    }
    outSettings = settings;
    return true;
}

void WriteSettlement(const SettlementSettings& settings, QJsonObject& inoutPlace)
{
    if (settings.IsEnabled == false)
    {
        return;
    }
    QJsonArray pins;
    for (const ParcelUse pin : settings.Pins)
    {
        pins.append(DescribeUse(pin));
    }
    inoutPlace.insert(SETTLEMENT,
                      QJsonObject{{QStringLiteral("x"), static_cast<foundation::float64>(settings.CentreMesh.X)},
                                  {QStringLiteral("z"), static_cast<foundation::float64>(settings.CentreMesh.Y)},
                                  {QStringLiteral("pairs"), settings.BlockPairs},
                                  {QStringLiteral("streetRadius"), settings.StreetRadius},
                                  {QStringLiteral("homes"), settings.Homes},
                                  {QStringLiteral("north"), DescribeUse(settings.North)},
                                  {QStringLiteral("south"), DescribeUse(settings.South)},
                                  {QStringLiteral("pins"), pins}});
}
} // namespace ludus::editor
