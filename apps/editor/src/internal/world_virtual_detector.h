#pragma once

#include "mesh_silhouette.h"

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>

#include <QJsonObject>
#include <QString>

namespace ludus::editor
{
// A default World's virtual detector entity is a passive measurement window: its size, grid, footprint and wavelength
// are component fields and its Transform places it. World extraction hands it to render graphs, and the Detector tab
// measures it on the CPU (internal/detector_measurement.h). One detector per World, as a scene has one.
// See docs/development/editor-workspace.md#measure-a-field-on-a-virtual-detector.

/// The default World's built-in virtual detector component identifier.
[[nodiscard]] QString GetVirtualDetectorComponentId();

/// Stable World and measurement-file identifier for a supported calibration.
[[nodiscard]] QString GetDetectorResponseName(graphics::renderer::VirtualDetectorResponse response);
/// Decode a calibration. Returns false for unknown names, leaving outResponse unchanged.
[[nodiscard]] bool ReadDetectorResponse(const QString& name, graphics::renderer::VirtualDetectorResponse& outResponse);

/// Build the detector of schema-validated component values and its entity's placement.
/// @param values Component values.
/// @param placement Transform with positive scales, which multiply the window's width and height.
/// @param sourceId Stable nonzero identity of the entity.
/// @param outDetector Unchanged on failure.
/// @param outError Names the value to change on failure; unchanged on success.
[[nodiscard]] bool ReadWorldVirtualDetector(const QJsonObject& values,
                                            const foundation::math::TransformTRS& placement,
                                            foundation::uint64 sourceId,
                                            graphics::renderer::VirtualDetector& outDetector,
                                            QString& outError);

/// Append the selection outline: the window's rectangle and a line from its centre along increasing columns.
/// @param windowWidth Component width in metres, before windowToWorld's scale.
/// @param windowHeight Component height in metres, before windowToWorld's scale.
/// @return False when storage runs out.
[[nodiscard]] bool AppendVirtualDetectorOutline(foundation::float32 windowWidth,
                                                foundation::float32 windowHeight,
                                                const foundation::math::Affine3& windowToWorld,
                                                const foundation::math::Matrix4& worldToClip,
                                                foundation::Array<SilhouetteSegment>& inoutSegments);
} // namespace ludus::editor
