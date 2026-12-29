#include "internal/world_terrain_probe.h"

#include "internal/world_terrain_cook.h"

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/physics/terrain_simulation.h>
#include <ludus/gameplay/terrain/terrain_stream.h>
#include <ludus/gameplay/world/entity_registry.h>
#include <ludus/physics/collision/debug_overlay.h>
#include <ludus/physics/collision/triangle_mesh.h>

#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <new>

namespace ludus::editor
{
using namespace foundation;
namespace
{
namespace terrain = gameplay::terrain;
namespace world = gameplay::world;
namespace collision = physics::collision;
using Status = terrain::TerrainStreamStatus;
constexpr float64 START_CLEARANCE_METRES = 2;
constexpr float64 END_BELOW_METRES = 1;
constexpr float64 SPHERE_RADIUS_METRES = 0.25;
constexpr float64 MAX_RADIUS_FRACTION = 0.25;
constexpr int32 DISTANCE_DECIMALS = 3;
constexpr usize CIRCLES_PER_SPHERE = 3;
constexpr usize PATH_MARKER_NORMAL_LINES = 5;
constexpr usize LINE_CAPACITY = 2 * CIRCLES_PER_SPHERE * collision::DEBUG_CIRCLE_SEGMENTS + PATH_MARKER_NORMAL_LINES;

math::Vector3 ToMesh(math::Vector3d point, math::Vector3 originMesh) noexcept
{
    return originMesh +
           math::Vector3{static_cast<float32>(point.X), static_cast<float32>(point.Y), static_cast<float32>(point.Z)};
}
} // namespace

struct WorldTerrainProbe::Snapshot final
{
    world::EntityRegistry Registry;
    terrain::TerrainSimulation Simulation;
    uint64 Sequence = 0;
    math::Vector3 OriginMesh{};
    math::Vector3d StartWorld{};
    float64 Radius = 0;
    float64 DefaultEnd = 0;

    bool Prepare(const TerrainCookedInspection& inspection, uint64 sequence)
    {
        const content::terrain::TerrainRevisionLayout& layout = inspection.Layout;
        const usize column = layout.PagesX / 2;
        const usize row = layout.PagesZ / 2;
        const usize index = row * layout.PagesX + column;
        terrain::TerrainStream stream;
        terrain::TerrainPageRequest request;
        uint64 generation = 0;
        const BorrowedView<const uint8> pack = inspection.Revision.GetPagePackBytes();
        if (stream.TryInitialize(1, layout.CellsPerPage) != Status::Success ||
            stream.TryBegin(inspection.Revision.GetManifestBytes(), {{}, {&index, 1}}, generation) != Status::Success ||
            stream.GetNext(request) != Status::Pending || request.Offset > pack.GetSize() ||
            request.Bytes > pack.GetSize() - request.Offset ||
            stream.TrySupply(request, {pack.GetDataOrNull() + request.Offset, request.Bytes}) != Status::Success ||
            stream.TryCommit(generation) != Status::Success || inspection.BorderLinesMesh.isEmpty() == true ||
            inspection.BorderLinesMesh.first().isEmpty() == true)
        {
            return false;
        }
        terrain::TerrainCoverage coverage;
        if (stream.TryPin({&index, 1}, coverage) != Status::Success)
        {
            return false;
        }
        const collision::TriangleMesh* meshOrNull = coverage.GetMeshOrNull(index);
        if (meshOrNull == nullptr)
        {
            return false;
        }
        const math::Aabb3 bounds = meshOrNull->GetBoundsMesh();
        const math::Vector3 base = inspection.BorderLinesMesh.first().first();
        OriginMesh = {base.X + static_cast<float32>(column) * bounds.Max.X,
                      0,
                      base.Z + static_cast<float32>(row) * bounds.Max.Z};
        const float64 edge = static_cast<float64>(bounds.Max.X);
        Radius = math::Min(SPHERE_RADIUS_METRES, MAX_RADIUS_FRACTION * edge);
        StartWorld = {edge * 0.5, static_cast<float64>(bounds.Max.Y) + START_CLEARANCE_METRES, edge * 0.5};
        DefaultEnd = static_cast<float64>(bounds.Min.Y) - END_BELOW_METRES;
        Sequence = sequence;
        world::EntityId entity;
        return Registry.TryInitialize(1) == world::Status::Success &&
               Registry.TryCreate(entity) == world::Status::Success &&
               Simulation.TryInstall(Registry,
                                     entity,
                                     stream,
                                     index,
                                     { .PositionWorld = StartWorld, .RadiusMetres = Radius }) == Status::Success;
    }
};

WorldTerrainProbe::WorldTerrainProbe(QWidget* parent)
    : QWidget(parent), Show(new QCheckBox(QStringLiteral("Inspect frozen collision"), this)),
      Endpoint(new QDoubleSpinBox(this)), mResult(new QLabel(this))
{
    Show->setObjectName(QStringLiteral("worldTerrainProbe"));
    Endpoint->setObjectName(QStringLiteral("worldTerrainProbeEnd"));
    Endpoint->setPrefix(QStringLiteral("End Y  "));
    Endpoint->setSuffix(QStringLiteral(" m"));
    Endpoint->setDecimals(DISTANCE_DECIMALS);
    Endpoint->setSingleStep(SPHERE_RADIUS_METRES);
    Endpoint->setKeyboardTracking(false);
    mResult->setObjectName(QStringLiteral("worldTerrainProbeResult"));
    mResult->setWordWrap(true);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(Show);
    layout->addWidget(Endpoint);
    layout->addWidget(mResult);
    Clear();
}
WorldTerrainProbe::~WorldTerrainProbe() = default;

void WorldTerrainProbe::Clear()
{
    mSnapshotOrNull.Reset();
    mOverlay = {};
    Endpoint->hide();
    mResult->clear();
    mResult->hide();
}

const TerrainProbeOverlay& WorldTerrainProbe::GetOverlay() const noexcept
{
    return mOverlay;
}

void WorldTerrainProbe::Refresh(const TerrainCookedInspection& inspection, uint64 sequence)
{
    if (Show->isChecked() == false)
    {
        Clear();
        return;
    }
    mOverlay = {};
    mResult->show();
    if (mSnapshotOrNull.Get() == nullptr || mSnapshotOrNull->Sequence != sequence ||
        mSnapshotOrNull->Simulation.GetFrame().Revision != inspection.Layout.Revision)
    {
        UniquePtr<Snapshot> candidate;
        candidate.Reset(new (std::nothrow) Snapshot);
        if (candidate.Get() == nullptr || candidate->Prepare(inspection, sequence) == false)
        {
            Endpoint->hide();
            mResult->setText(
                QStringLiteral("Collision page unavailable. Reduce the terrain page size and refresh the draft."));
            return;
        }
        mSnapshotOrNull = Move(candidate);
        const QSignalBlocker block(Endpoint);
        Endpoint->setRange(mSnapshotOrNull->DefaultEnd, mSnapshotOrNull->StartWorld.Y);
        Endpoint->setValue(mSnapshotOrNull->DefaultEnd);
    }
    Endpoint->show();
    Snapshot& snapshot = *mSnapshotOrNull;
    math::Vector3d endWorld = snapshot.StartWorld;
    endWorld.Y = Endpoint->value();
    StaticArray<collision::DebugLine, LINE_CAPACITY> storage;
    collision::DebugLineBuffer lines(storage);
    terrain::TerrainProbe probe;
    if (snapshot.Simulation.TryProbe(snapshot.StartWorld, endWorld, snapshot.Radius, lines, probe) != Status::Success)
    {
        mResult->setText(QStringLiteral("The sweep failed. Change End Y or refresh the terrain."));
        return;
    }
    for (const collision::DebugLine& line : lines.GetLines())
    {
        const math::Vector3 start = ToMesh(line.StartWorld, snapshot.OriginMesh);
        const math::Vector3 end = ToMesh(line.EndWorld, snapshot.OriginMesh);
        mOverlay.LinesMesh.append({start, end});
        if (line.Kind == collision::DebugLineKind::HitNormal)
        {
            mOverlay.HasNormal = true;
            mOverlay.NormalTipMesh = end;
        }
    }
    const bool hasHit = probe.Hit.HasHit;
    mOverlay.AnchorMesh =
        ToMesh(probe.Hit.HasWitness == true ? probe.Hit.WitnessPositionWorld : endWorld, snapshot.OriginMesh);
    const float64 distance = hasHit == true ? probe.Hit.DistanceMeters : math::Abs(snapshot.StartWorld.Y - endWorld.Y);
    mOverlay.Readout = (hasHit == true ? QStringLiteral("Hit at %1 m") : QStringLiteral("Miss over %1 m"))
                           .arg(distance, 0, 'f', DISTANCE_DECIMALS);
    mResult->setText(QStringLiteral("%1 · paused tick %2 · preview %3 · terrain revision %4 · collision epoch %5. "
                                    "Page %6, local radius %7 m. Raise End Y to shorten the sweep.")
                         .arg(mOverlay.Readout)
                         .arg(probe.Tick)
                         .arg(sequence)
                         .arg(probe.Revision)
                         .arg(probe.Epoch)
                         .arg(snapshot.Simulation.GetFrame().Page)
                         .arg(snapshot.Radius));
}
} // namespace ludus::editor
