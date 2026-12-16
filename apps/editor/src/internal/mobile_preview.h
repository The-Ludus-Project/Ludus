#pragma once

#include <QStringList>

namespace ludus::editor
{
// Preview a cooked M5 route in isolation. An optional destination captures
// the exact texture shown in the viewer without resampling or window chrome.
[[nodiscard]] int RunMobilePreview(const QStringList& arguments);
} // namespace ludus::editor
