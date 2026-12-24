#include "internal/graph_pixel_reader.h"

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/base/types.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>

#include "internal/texture_comparison.h"
#include "internal/texture_inspection.h"

namespace ludus::editor
{
using namespace foundation;
namespace rhi = graphics::rhi;
namespace format = content::render_graph_format;

void GraphPixelReader::Begin(QPointF position)
{
    Reset();
    if ((position.x() >= 0 && position.x() < 1 && position.y() >= 0 && position.y() < 1) == false)
    {
        mReport = QStringLiteral("Click inside the rendered image, away from the letterbox.");
        return;
    }
    mPosition = position;
    mIndex = 0;
}

void GraphPixelReader::Reset() noexcept
{
    mReader.Release();
    mIndex = -1;
    mReport.clear();
}

void GraphPixelReader::Poll(rhi::DeviceHandle device,
                            rhi::SurfaceHandle surface,
                            const graphics::renderer::RenderGraph& graph,
                            const RenderGraphTargetCatalogue& catalogue)
{
    while (mIndex >= 0 && mIndex < catalogue.Targets.size())
    {
        const RenderGraphTarget& target = catalogue.Targets[mIndex];
        if (target.IsBuffer == true)
        {
            ++mIndex;
            continue;
        }
        const uint32 x = static_cast<uint32>(mPosition.x() * target.Width);
        const uint32 y = static_cast<uint32>(mPosition.y() * target.Height);
        const TexelEncoding encoding = target.IsDepth == true ? TexelEncoding::Depth32Float
                                       : target.Encoding == format::ColorEncoding::Rgba16Float
                                           ? TexelEncoding::Rgba16Float
                                           : TexelEncoding::Rgba8Unorm;
        QString value = target.UnavailableReason;
        if (target.IsSurface == true)
        {
            value = QStringLiteral("Host surface. Export a stored texture to inspect it.");
        }
        else if (encoding == TexelEncoding::Rgba16Float)
        {
            value = QStringLiteral("Unsupported readback format. Write diagnostic channels to an RGBA8Unorm target.");
        }
        if (value.isEmpty() == true)
        {
            RenderTargetReadStatus status = RenderTargetReadStatus::Failed;
            if (mReader.IsBusy() == true)
            {
                status = mReader.Poll();
            }
            else
            {
                rhi::TextureHandle texture;
                rhi::TextureAspect aspect = rhi::TextureAspect::Color;
                if (graph.GetResourceAllocation(target.Resource, texture, aspect) == rhi::RasterStatus::Ready)
                {
                    status = mReader.Begin(device,
                                           surface,
                                           texture,
                                           aspect,
                                           target.Width,
                                           target.Height,
                                           false,
                                           { .X = x, .Y = y, .Width = 1, .Height = 1 });
                }
            }
            if (status == RenderTargetReadStatus::Pending)
            {
                return;
            }
            if (status == RenderTargetReadStatus::Complete)
            {
                value = DescribePixel(mReader.TakeTexture(), x, y);
            }
            else
            {
                mReader.Cancel();
                value = status == RenderTargetReadStatus::Undefined
                            ? QStringLiteral("Undefined. Set the final pass to Store and rebuild.")
                            : QStringLiteral("Readback failed. Step a complete frame and retry.");
            }
        }
        mReport += QStringLiteral("%1%2 · %3 · %4  %5\n")
                       .arg(target.Name,
                            target.IsExported == true ? QStringLiteral(" (output)") : QString{},
                            GetEncodingName(encoding))
                       .arg(DescribeTextureTransfer(target.Transfer), value);
        ++mIndex;
    }
    mIndex = -1;
}
} // namespace ludus::editor
