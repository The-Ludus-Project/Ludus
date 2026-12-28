#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/math/vector.hpp>

#include "terrain_probe_overlay.h"

#include <QList>
#include <QString>
#include <QWidget>

class QCheckBox;
class QDoubleSpinBox;
class QLabel;

namespace ludus::editor
{
struct TerrainCookedInspection;

/// Owns a paused inspection world. Endpoint edits only query the accepted snapshot.
class WorldTerrainProbe final : public QWidget
{
public:
    explicit WorldTerrainProbe(QWidget* parent);
    ~WorldTerrainProbe() override;
    void Clear();
    void Refresh(const TerrainCookedInspection& inspection, foundation::uint64 sequence);
    [[nodiscard]] const TerrainProbeOverlay& GetOverlay() const noexcept;

    QCheckBox* Show;
    QDoubleSpinBox* Endpoint;

private:
    struct Snapshot;
    foundation::UniquePtr<Snapshot> mSnapshotOrNull;
    QLabel* mResult;
    TerrainProbeOverlay mOverlay;
};
} // namespace ludus::editor
