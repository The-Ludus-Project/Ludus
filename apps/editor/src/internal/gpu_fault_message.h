#pragma once

#include <ludus/graphics/rhi/gpu_scope.h>

#include <QString>

namespace ludus::editor
{
inline QString AppendGpuFaultPass(const QString& message, graphics::rhi::DeviceHandle device)
{
    graphics::rhi::GpuFaultPass pass;
    if (graphics::rhi::GetGpuFaultPass(device, pass) == false)
    {
        return message;
    }
    const QString name = QString::fromUtf8(pass.Name.Text.GetData());
    return message + (pass.IsApproximate == true
                          ? QStringLiteral(" Last observed GPU pass was %1 (approximate).").arg(name)
                          : QStringLiteral(" Metal reported a fault in encoder %1.").arg(name));
}
} // namespace ludus::editor
