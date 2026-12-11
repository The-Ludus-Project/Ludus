#pragma once

class QWidget;

namespace ludus::editor
{
class RenderPreview;

/// Open the transient composition controls over a World viewport.
void ShowCameraCompositionPreview(RenderPreview& inoutPreview, QWidget& inoutParent);
} // namespace ludus::editor
