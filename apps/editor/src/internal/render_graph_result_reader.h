#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/graphics/renderer/result_readback.hpp>

#include "internal/render_graph_targets.h"

#include <QJsonArray>
#include <QString>
#include <QVector>

namespace ludus::editor
{
/// The last render the drawing generation completed. Its exports and persistent buffers hold these results until the
/// next submission.
struct RenderGraphCompletedRender final
{
    foundation::uint64 Serial = 0; ///< Counts completed submissions; zero before the first one.
    foundation::uint64 Generation = 0;
    foundation::uint64 Revision = 0; ///< World revision of the render.
    foundation::uint32 Samples = 0;  ///< Ray samples submitted for that revision.
    /// The render submitted the last ray sample and the last shadow map of that revision.
    bool IsAccumulationComplete = false;
};

/// One delivered or failed read. Values follow the port order of the request.
struct RenderGraphResultValues final
{
    foundation::uint64 Request = 0;
    RenderGraphCompletedRender Producer;
    QVector<foundation::float64> Values;
    QString Problem; ///< Cause and repair of a failed read; empty with Values.
};

/// How one endpoint's data becomes the numbers a callback receives.
[[nodiscard]] QString DescribeRenderGraphResultPort(const QJsonObject& port);

/// @brief Copies exported textures and persistent buffers of a graph preview for render scripts (RS5).
///
/// The ports use the saved render-script shape (docs/development/render-graph-authoring.md). An RGBA8 export yields
/// the mean of each channel. A buffer yields every field of every record, or one sum per field when that would exceed
/// the callback's 32 values. Copies never wait for the GPU. GUI thread only.
class RenderGraphResultReader final
{
public:
    /// Order a copy of the completed render. Call only between frames of graph.
    /// @param request Nonzero serial, unique among outstanding reads.
    /// @param outProblem Cause and repair on failure; unchanged on success.
    /// @return False with nothing outstanding.
    [[nodiscard]] bool Request(graphics::rhi::DeviceHandle device,
                               const graphics::renderer::RenderGraph& graph,
                               const RenderGraphTargetCatalogue& catalogue,
                               const RenderGraphCompletedRender& producer,
                               foundation::uint64 request,
                               const QJsonArray& ports,
                               QString& outProblem);
    /// Release one outstanding read; its completion is never delivered.
    void Cancel(foundation::uint64 request) noexcept;
    /// Take one finished read. False while none has finished.
    [[nodiscard]] bool Poll(RenderGraphResultValues& outValues);
    [[nodiscard]] bool IsBusy() const noexcept
    {
        return mPending.isEmpty() == false;
    }
    /// Drop every read. Call before the device is destroyed.
    void Reset() noexcept;

private:
    /// What finishing one read needs besides its values.
    struct Pending final
    {
        foundation::uint64 Request = 0;
        RenderGraphCompletedRender Producer;
        /// Divisor of each value: the pixel count for a channel mean, otherwise one.
        QVector<foundation::float64> Divisors;
    };

    graphics::renderer::ResultReadback mReadback;
    QVector<Pending> mPending;
    bool mIsInitialized = false;
};
} // namespace ludus::editor
