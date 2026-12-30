#pragma once

// Uploads packed World Data and offers it to the previewed graph (WD6). The drawn frame keeps its records until a
// newer version is ready and compatible; a graph built with another layout keeps the version it can read.

#include "internal/world_data_render_state.h"

#include <ludus/foundation/base/types.h>

#include <ludus/graphics/renderer/external_input.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/rhi/device.h>

#include <QHash>
#include <QString>
#include <QVector>

namespace ludus::editor
{
/// Belongs to one RenderGraphPreview. GUI thread, between frames.
class WorldDataRenderFeed final
{
public:
    /// Replace the records of every input. An input that is left out reads an empty set again.
    void SetRecords(const QVector<WorldDataRecordSet>& records);
    /// Forget every GPU object before its device or activation is released. The records stay for the next one.
    void Release();
    /// Upload new versions and offer the ready ones that a live generation can read.
    /// @return Whether the next Update must bind something new.
    [[nodiscard]] bool Advance(graphics::rhi::DeviceHandle device,
                               graphics::renderer::RenderGraphActivation& inoutActivation);
    /// Whether an upload is still being validated.
    [[nodiscard]] bool HasPendingWork() const noexcept;
    /// Whether records that a live generation could still read have not been offered to it. A changed World waits for
    /// them, so its image never combines new geometry with old records.
    [[nodiscard]] bool IsAwaitingOffer() const noexcept;
    /// Whether a changed World can be drawn with its records. False while an upload is pending, and while the drawn
    /// graph refuses the records of an input until it is built again.
    [[nodiscard]] bool CanUpdate() const noexcept;
    /// Whether the drawn graph still reads the previous records of an input, because only a graph that is built again
    /// can read the newest.
    [[nodiscard]] bool IsRefusedByDrawnGraph() const noexcept;
    /// Note what an accepted Update of the drawing generation bound for a scene revision.
    void AcceptUpdate(const graphics::renderer::RenderGraph& graph, foundation::uint64 sceneRevision);
    /// Note that a frame of a scene revision is on screen.
    void Present(foundation::uint64 sceneRevision);
    [[nodiscard]] WorldDataRenderState GetState(const QString& input) const;

private:
    /// One uploaded version.
    struct Upload final
    {
        foundation::uint64 Version = 0;
        foundation::int64 ActiveCount = 0;
        foundation::int64 Bytes = 0;
    };
    struct Input final
    {
        WorldDataRecordSet Records;
        graphics::renderer::RenderGraphExternalInput Publication;
        foundation::uint64 Revision = 0;
        bool IsPublished = false;
        bool IsOffered = false;
        QString Problem;
        bool ShouldBuild = false;
        bool IsRefused = false;
    };
    using Uploads = QHash<QString, Upload>;

    void publish(Input& inoutInput, graphics::rhi::DeviceHandle device);
    [[nodiscard]] bool offer(Input& inoutInput, graphics::renderer::RenderGraphActivation& inoutActivation);

    QVector<Input> mInputs;
    /// Uploads by revision, which the graph reports back. Older ones leave when a newer one is on screen.
    QHash<foundation::uint64, Upload> mUploads;
    Uploads mAccepted;
    Uploads mPresented;
    foundation::uint64 mAcceptedRevision = 0;
    foundation::uint64 mNextRevision = 1;
    foundation::uint64 mGeneration = 0;
    bool mHasRemovedInput = false;
};
} // namespace ludus::editor
