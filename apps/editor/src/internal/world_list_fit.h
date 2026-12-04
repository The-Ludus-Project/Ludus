#pragma once

#include <ludus/foundation/base/types.h>

#include <QtGlobal>

QT_BEGIN_NAMESPACE
class QTreeWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Heights, in logical pixels, that fit a World sidebar list to its rows. The Lights and Materials lists use them so
/// a short list does not leave a tall empty area above its commands, and a long list scrolls.
struct WorldListFit final
{
    /// Header and the fewest rows worth showing; a list squeezed below this scrolls.
    foundation::int32 MinimumHeight = 0;
    /// Header and the rows to show by default: at least a few, at most a screenful.
    foundation::int32 PreferredHeight = 0;
    /// The whole list when it is short, so its commands sit directly under its last row; unlimited for a long list.
    foundation::int32 MaximumHeight = 0;
};

/// Measure `tree`'s visible rows (rows under a collapsed row do not count).
[[nodiscard]] WorldListFit MeasureWorldListFit(const QTreeWidget& tree);

/// Apply the minimum and maximum of MeasureWorldListFit(`inoutTree`) and return the measurement.
WorldListFit ApplyWorldListFit(QTreeWidget& inoutTree);
} // namespace ludus::editor
