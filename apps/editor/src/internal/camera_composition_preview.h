#pragma once

class QWidget;

namespace ludus::editor
{
class RenderPreview;

/// Open the transient composition controls over a World viewport.
void ShowCameraCompositionPreview(RenderPreview& inoutPreview, QWidget& inoutParent);
/// Close the controls and return the viewport's own camera. A viewport calls it before its other children go away,
/// because the returned camera updates them.
void CloseCameraCompositionPreview(QWidget& inoutParent);
} // namespace ludus::editor
