#pragma once

#include "internal/detector_measurement.h"

#include <ludus/foundation/base/types.h>

#include <QJsonObject>
#include <QSize>

namespace ludus::editor
{
/// Three slit widths on two grids, plus two uniform controls.
inline constexpr qsizetype DETECTOR_TRIAL_COUNT = 8;
inline constexpr qsizetype MAX_SWEEP_BYTES = (DETECTOR_TRIAL_COUNT + 1) * MAX_DETECTOR_FILE_BYTES;
struct DetectorTrial final
{
    foundation::float32 OpeningWorld = 0; ///< Zero removes the screens for the uniform control.
    foundation::uint32 Cell = 0;
    DetectorMeasurement Measurement;
};

struct DetectorSweep final
{
    QJsonObject Recipe;
    QVector<DetectorTrial> Trials;
    QString Error;
};

/// Plan the two grids and control on an immutable slit snapshot. No geometry work until RunDetectorSweep.
[[nodiscard]] DetectorSweep PlanDetectorSweep(const RenderScene& scene, foundation::uint32 cell, QSize alternate);
/// Run a validated plan on a worker. No camera or live document is consulted.
[[nodiscard]] DetectorSweep RunDetectorSweep(RenderScene scene, DetectorSweep plan);
/// A recipe can be saved before measuring. Evidence also carries all raw records.
[[nodiscard]] QByteArray EncodeDetectorSweep(const DetectorSweep& sweep, bool shouldIncludeEvidence);
/// Evidence opens offline. Recipes must match the supplied snapshot before dispatch.
[[nodiscard]] DetectorSweep DecodeDetectorSweep(const QByteArray& bytes, const RenderScene& scene);
/// The native Detector tab opens a separate, frozen view of the selected measurement.
void OpenDetectorInspector(QWidget& inoutParent,
                           const RenderScene& scene,
                           const DetectorMeasurement& measurement,
                           foundation::int32 selectedCell);
} // namespace ludus::editor
