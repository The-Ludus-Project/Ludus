#include <ludus/graphics/renderer/render_graph_activation.hpp>

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/frame_producer.h>

namespace ludus::graphics::renderer
{
using namespace foundation;
using Status = rhi::RasterStatus;

bool RenderGraphMissingCapabilities::IsUnsupported() const noexcept
{
    return IsComputeDispatchMissing == true || IsWritableStorageMissing == true ||
           IsRgba16FloatAttachmentMissing == true || IsCookedShaderMissing == true || IsMetalFxSpatialMissing == true ||
           IsNativeRayTracingMissing == true;
}

// Thanks to Phillip M. Yelland, "Creating Host Compliance in a Portable Framework: A Study in the Reuse
// of Design Patterns", Pattern 1, https://www.laputan.org/pub/sag/yelland.pdf. The host's saved request
// stays portable while each device reconstructs an effective choice.
// Thanks to Tobias Persson, "The Machinery Shader System (part 3)", "Systems",
// https://ruby0x1.github.io/machinery_blog_archive/post/the-machinery-shader-system-part-3/index.html.
// Compatibility depends on each cooked choice's own requirements; authored preference orders compatible choices.
Status SelectRenderGraphBrowserConfiguration(rhi::DeviceHandle device,
                                             BorrowedView<const RenderGraphBrowserConfiguration> configurations,
                                             RenderGraphBrowserSelection& outSelection) noexcept
{
    if (configurations.IsValid() == false || configurations.IsEmpty() == true)
    {
        return Status::InvalidDescription;
    }
    for (usize index = 0; index < configurations.GetSize(); ++index)
    {
        const RenderGraphBrowserConfiguration& configuration = configurations[index];
        const RenderGraphPackage* packageOrNull = configuration.Package.Get();
        if (configuration.Name.IsValid() == false || configuration.Name.IsEmpty() == true || packageOrNull == nullptr ||
            packageOrNull->IsLoaded() == false || packageOrNull->IsRayPathCapture() == true ||
            packageOrNull->IsCaptureProfile() == true ||
            (index != 0 && UsesRayTracing(packageOrNull->GetPlan()) == true))
        {
            return Status::InvalidDescription;
        }
    }
    rhi::DeviceInfo information;
    const rhi::DeviceStatus deviceStatus = rhi::GetDeviceInfo(device, information);
    if (deviceStatus != rhi::DeviceStatus::Ready)
    {
        return rhi::ToRasterStatus(deviceStatus);
    }
    RenderGraphBrowserSelection selection;
    selection.Backend = information.Startup.SelectedBackend;
    if (selection.Backend != rhi::Backend::WebGPU && selection.Backend != rhi::Backend::WebGL2)
    {
        return Status::InvalidDescription;
    }
    selection.RequestedName = configurations[0].Name;
    selection.RequestedMissing = configurations[0].Package->GetMissingBrowserCapabilities(information);
    if (selection.RequestedMissing.IsUnsupported() == false)
    {
        selection.EffectiveIndex = 0;
    }
    else if (selection.Backend == rhi::Backend::WebGL2)
    {
        for (usize index = 1; index < configurations.GetSize(); ++index)
        {
            const RenderGraphMissingCapabilities missing =
                configurations[index].Package->GetMissingBrowserCapabilities(information);
            if (missing.IsUnsupported() == false)
            {
                selection.EffectiveIndex = index;
                break;
            }
            selection.FallbacksMissing.IsRgba16FloatAttachmentMissing =
                selection.FallbacksMissing.IsRgba16FloatAttachmentMissing == true ||
                missing.IsRgba16FloatAttachmentMissing == true;
            selection.FallbacksMissing.IsCookedShaderMissing =
                selection.FallbacksMissing.IsCookedShaderMissing == true || missing.IsCookedShaderMissing == true;
            selection.FallbacksMissing.IsMetalFxSpatialMissing =
                selection.FallbacksMissing.IsMetalFxSpatialMissing == true || missing.IsMetalFxSpatialMissing == true;
        }
    }
    if (selection.EffectiveIndex == RenderGraphBrowserSelection::NO_CONFIGURATION)
    {
        outSelection = selection;
        return Status::Unsupported;
    }
    selection.EffectiveName = configurations[selection.EffectiveIndex].Name;
    outSelection = selection;
    return Status::Ready;
}

} // namespace ludus::graphics::renderer
