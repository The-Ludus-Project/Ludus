#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <QLineF>
#include <QList>
#include <QPointF>
#include <QString>

namespace ludus::editor
{
struct TerrainProbeOverlay final
{
    QList<QList<foundation::math::Vector3>> LinesMesh;
    foundation::math::Vector3 AnchorMesh{};
    foundation::math::Vector3 NormalTipMesh{};
    QString Readout;
    bool HasNormal = false;
    bool operator==(const TerrainProbeOverlay&) const = default;
};

/// Cross and normal arrow in logical pixels. A head-on normal has no projected direction.
inline constexpr foundation::usize PROBE_MARKER_LINES = 5;
using ProbeMarker = foundation::FixedArray<QLineF, PROBE_MARKER_LINES>;
[[nodiscard]] ProbeMarker MakeProbeMarker(QPointF anchorPixel, QPointF normalTipPixel);
} // namespace ludus::editor
