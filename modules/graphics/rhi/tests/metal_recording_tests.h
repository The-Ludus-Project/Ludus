#pragma once
#include "ordered_frame.h"
#include <ludus/graphics/rhi/device.h>

namespace ludus::graphics::rhi::testing
{
void CheckMetalRecording(DeviceHandle device, SurfaceHandle surface, const qa::OrderedFrameInputs& inputs);
}
