#pragma once

#include <ludus/graphics/renderer/analytic_surface.hpp>

#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
// An Analytic Surface with the Planar Mask shape stores its openings in component fields: how many there are, the two
// ends of each, and whether the first or last one is open without end. The Transform places the mask and scales the
// openings. See docs/development/editor-workspace.md#place-a-planar-mask.

/// Component fields that hold a mask's openings, in schema order. Worlds saved before planar masks omit them.
[[nodiscard]] const QStringList& GetWorldPlanarMaskProperties();
/// Whether a component field belongs to GetWorldPlanarMaskProperties.
[[nodiscard]] bool IsWorldPlanarMaskProperty(const QString& property);
/// Whether Analytic Surface values select the Planar Mask shape.
[[nodiscard]] bool IsWorldPlanarMask(const QJsonObject& values);
/// Build the openings of schema-validated Analytic Surface values. A missing field takes its schema default.
/// @param values Component values.
/// @param outMask Unchanged on failure.
/// @param outError Names the opening, its numbers and the field to change on failure; unchanged on success.
/// @return False for ends that are out of range or order.
[[nodiscard]] bool
ReadWorldPlanarMask(const QJsonObject& values, graphics::renderer::PlanarMask& outMask, QString& outError);
} // namespace ludus::editor
