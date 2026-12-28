#include "internal/terrain_probe_overlay.h"
#include "internal/viewport_object_overlay.h"
#include "internal/viewport_overlay_layer.h"
#include "internal/world_terrain_cook.h"
#include "internal/world_terrain_probe.h"
#include "terrain_physics_fixture.h"

#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QImage>
#include <QLabel>
#include <QPainter>

#include <catch2/catch_test_macros.hpp>

namespace ludus::editor
{
namespace
{
namespace fixture = terrain_physics_fixture;
TerrainCookedInspection CookInspection()
{
    TerrainCookedInspection inspection;
    REQUIRE(fixture::TryCook(fixture::INITIAL_PAGE, inspection.Revision) == true);
    content::terrain::TerrainManifest manifest;
    REQUIRE(content::terrain::TryReadTerrainManifest(inspection.Revision.GetManifestBytes(), manifest) ==
            content::terrain::TerrainCookStatus::Success);
    inspection.Layout = manifest.GetLayout();
    inspection.BorderLinesMesh.append({foundation::math::Vector3{-2, 0, -2}});
    return inspection;
}
} // namespace

TEST_CASE("A frozen terrain sweep changes only the inspection overlay",
          "[editor][world][terrain][physics][terrain-probe]")
{
    const TerrainCookedInspection inspection = CookInspection();
    QWidget parent;
    WorldTerrainProbe probe(&parent);
    probe.Show->setChecked(true);
    probe.Refresh(inspection, 1);
    const QLabel* resultOrNull = probe.findChild<QLabel*>(QStringLiteral("worldTerrainProbeResult"));
    REQUIRE(resultOrNull != nullptr);
    INFO(resultOrNull->text().toStdString());
    CHECK(probe.Endpoint->value() == fixture::HIT_END);
    CHECK(probe.GetOverlay().Readout == QStringLiteral("Hit at 1.750 m"));
    REQUIRE(probe.GetOverlay().HasNormal == true);
    CHECK(probe.GetOverlay().NormalTipMesh.Y > probe.GetOverlay().AnchorMesh.Y);
    CHECK(resultOrNull->text().contains(QStringLiteral("paused tick 0")) == true);
    CHECK(resultOrNull->text().contains(QStringLiteral("terrain revision 1")) == true);
    const QString frozen = resultOrNull->text().section(QStringLiteral(" · "), 1);
    probe.Endpoint->setValue(fixture::MISS_END);
    probe.Refresh(inspection, 1);
    CHECK(probe.GetOverlay().Readout == QStringLiteral("Miss over 1.000 m"));
    CHECK(probe.GetOverlay().HasNormal == false);
    CHECK(resultOrNull->text().endsWith(frozen) == true);
    probe.Show->setChecked(false);
    probe.Refresh(inspection, 1);
    CHECK(probe.GetOverlay().LinesMesh.isEmpty() == true);
    CHECK(probe.GetOverlay().Readout.isEmpty() == true);
}

TEST_CASE("Projected probe marker and arrow survive fractional camera motion",
          "[editor][world][terrain][physics][terrain-probe]")
{
    const TerrainCookedInspection inspection = CookInspection();
    QWidget parent;
    WorldTerrainProbe probe(&parent);
    probe.Show->setChecked(true);
    probe.Refresh(inspection, 1);
    const TerrainProbeOverlay hit = probe.GetOverlay();
    REQUIRE(hit.HasNormal == true);
    probe.Endpoint->setValue(fixture::MISS_END);
    probe.Refresh(inspection, 1);
    const TerrainProbeOverlay& miss = probe.GetOverlay();
    REQUIRE(miss.HasNormal == false);
    for (const foundation::int32 density : {1, 2})
    {
        for (foundation::int32 frame = 0; frame < 16; ++frame)
        {
            const foundation::float64 offset = static_cast<foundation::float64>(frame) / 16;
            // Side-on orthographic view. Pan across one logical pixel in both axes.
            const auto project = [offset](foundation::math::Vector3 pointMesh) {
                return QPointF(32 + offset + 16 * static_cast<foundation::float64>(pointMesh.X),
                               40 - offset - 16 * static_cast<foundation::float64>(pointMesh.Y));
            };
            const QPointF anchor = project(hit.AnchorMesh);
            const ProbeMarker marker = MakeProbeMarker(anchor, project(hit.NormalTipMesh));
            REQUIRE(marker.GetSize() == PROBE_MARKER_LINES);
            ViewportObjectOverlay overlay;
            overlay.FramePixel = QRectF(0, 0, 64, 64);
            for (const QLineF& line : marker)
            {
                REQUIRE(overlay.OutlineLinesPixel.TryAdd(line) == true);
            }
            QImage image(64 * density, 64 * density, QImage::Format_ARGB32_Premultiplied);
            image.setDevicePixelRatio(density);
            image.fill(Qt::transparent);
            QPainter painter(&image);
            PaintViewportObjectOverlay(painter, overlay);
            REQUIRE(painter.end() == true);
            // Cross centre, arrow tip and both wings. No arrow in the opposite direction.
            for (const QPointF point :
                 {anchor, anchor + QPointF(0, -24), anchor + QPointF(-4, -18), anchor + QPointF(4, -18)})
            {
                CHECK(qAlpha(image.pixel((point * density).toPoint())) > 0);
            }
            CHECK(qAlpha(image.pixel(((anchor + QPointF(0, 18)) * density).toPoint())) == 0);

            // Repaint just the shorter sweep. The old contact must be clear on every frame.
            overlay.OutlineLinesPixel.Clear();
            for (const QList<foundation::math::Vector3>& line : miss.LinesMesh)
            {
                REQUIRE(overlay.OutlineLinesPixel.TryAdd(QLineF(project(line.first()), project(line.last()))) == true);
            }
            image.fill(Qt::transparent);
            REQUIRE(painter.begin(&image) == true);
            PaintViewportObjectOverlay(painter, overlay);
            REQUIRE(painter.end() == true);
            CHECK(qAlpha(image.pixel((anchor * density).toPoint())) == 0);
            CHECK(qAlpha(image.pixel((project(miss.AnchorMesh) * density).toPoint())) > 0);
        }
    }
}
} // namespace ludus::editor
