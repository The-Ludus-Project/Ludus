#pragma once

#include <ludus/content/procedural/architecture/building_plan.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <QJsonObject>
#include <QList>
#include <QRectF>
#include <QString>

namespace ludus::content::terrain
{
struct TerrainRoutes;
}

namespace ludus::editor
{
struct TerrainBuild;
struct TerrainRouteSettings;
struct TerrainRouteBuild;

inline constexpr foundation::int32 MAX_BLOCK_PAIRS = 3;
inline constexpr foundation::int32 PARCELS_PER_PAIR = 4;
inline constexpr foundation::int32 MAX_SETTLEMENT_PARCELS = MAX_BLOCK_PAIRS * PARCELS_PER_PAIR;
inline constexpr foundation::int32 DEFAULT_HOME_DEMAND = 5;
inline constexpr foundation::int32 MAX_SETTLEMENT_CENTRE_METRES = 128;
inline constexpr foundation::int32 MIN_STREET_RADIUS_METRES = 2;
inline constexpr foundation::int32 MAX_STREET_RADIUS_METRES = 8;
inline constexpr foundation::int32 DEFAULT_STREET_RADIUS_METRES = 4;

enum class ParcelUse : foundation::uint8
{
    Automatic,
    Cottage,
    Terrace,
    Farm,
    Green,
    Vacant,
};

/// Local addresses expand from the middle of the street. The first four are NW, NE, SW, SE.
struct SettlementSettings final
{
    bool IsEnabled = false;
    foundation::math::Vector2 CentreMesh{};
    foundation::int32 BlockPairs = 2;
    foundation::int32 StreetRadius = DEFAULT_STREET_RADIUS_METRES;
    foundation::int32 Homes = DEFAULT_HOME_DEMAND;
    ParcelUse North = ParcelUse::Cottage;
    ParcelUse South = ParcelUse::Cottage;
    foundation::StaticArray<ParcelUse, MAX_SETTLEMENT_PARCELS> Pins{ParcelUse::Green};
};

/// One addressed plot in its anchor's scope. Rectangles use terrain X and Z in metres.
struct SettlementParcel final
{
    foundation::int32 Number = 0;
    ParcelUse Use = ParcelUse::Vacant;
    QRectF LotMesh;
    QRectF BuildingMesh;
    QList<content::procedural::FacadeSlot> Modules;
    QList<foundation::math::Vector3> PathMesh;
    QString Conflict;
    QList<QList<foundation::math::Vector3>> LinesMesh;
    bool operator==(const SettlementParcel&) const = default;
};

struct SettlementPlan final
{
    QRectF BoundaryMesh;
    QRectF StreetMesh;
    QList<SettlementParcel> Parcels;
    QString Summary;
    foundation::int32 MissingHomes = 0;
    bool operator==(const SettlementPlan&) const = default;
};

[[nodiscard]] QString DescribeParcel(foundation::int32 number);
[[nodiscard]] QString DescribeUse(ParcelUse use);
[[nodiscard]] bool ReadSettlement(const QJsonObject& place, SettlementSettings& outSettings);
void WriteSettlement(const SettlementSettings& settings, QJsonObject& inoutPlace);
/// Attach proposals to anchor reports. The solved network and terrain remain unchanged.
void PlanSettlements(const TerrainRouteSettings& settings,
                     const TerrainBuild& ground,
                     const content::terrain::TerrainRoutes& routes,
                     TerrainRouteBuild& inoutBuild);
} // namespace ludus::editor
