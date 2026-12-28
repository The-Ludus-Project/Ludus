#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/content/render_graph_format/external_input.h>
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/graphics/rhi/raster.h>

namespace ludus::graphics::renderer
{
class RenderGraph;
class RenderGraphActivation;
namespace internal
{
struct ExternalInputPublication;
} // namespace internal

/// Complete records of one external input, borrowed only for the RenderGraphExternalInput::Publish call. Take Target,
/// LayoutDigest, Stride and Capacity from the layout that the graph compiler generated for the record type; do not
/// write them by hand.
struct RenderGraphExternalInputDescription final
{
    /// Shader target of the layout. A graph running on another backend rejects the publication.
    content::render_graph_format::ShaderTarget Target = content::render_graph_format::ShaderTarget::Spirv;
    /// IDENTITY_BYTES digest of the record layout for Target (content::render_graph_format::ExternalInput).
    foundation::BorrowedView<const foundation::uint8> LayoutDigest;
    foundation::usize Stride = 0;      ///< Record size in bytes with tail padding, a positive multiple of four.
    foundation::usize Capacity = 0;    ///< Declared record capacity; equal to the graph's declaration.
    foundation::uint64 Revision = 0;   ///< Nonzero identity of these records, chosen by the producer.
    foundation::usize ActiveCount = 0; ///< Records the shader may load. Zero publishes an empty set.
    /// Packed little-endian records: at least ActiveCount and at most Capacity whole records. Records after the active
    /// ones are uploaded but no generated load can reach them.
    foundation::BorrowedView<const foundation::uint8> Records;
};
/// Immutable read-only GPU publication of one external input's records and their active count.
///
/// The object is a shared owner: copies and every graph that binds it keep the storage alive, so a producer may replace
/// or drop its copy at any time between frames. Records never change after Publish; publish a new object for new
/// records. The graph never writes the storage, and no handle to it is exposed. All calls, including the destruction of
/// the last owner, use the RHI owner thread between frames, and the device outlives every owner.
class RenderGraphExternalInput final
{
public:
    /// Upload one complete publication and replace this owner's previous one. Nothing is truncated.
    /// @param device Ready device whose graphs will bind the records.
    /// @param description Borrowed records and their generated layout.
    /// @return Ready, or Pending while the backend validates the buffer (poll GetStatus). CapacityExceeded when the
    /// active count or the records exceed Capacity, or when the buffer exceeds MAX_RAY_BUFFER_BYTES or the device's
    /// storage range; InvalidDescription for a malformed layout, a zero revision, or records that do not fill every
    /// active element; OutOfMemory; otherwise the device's status. Failure keeps the previous publication.
    [[nodiscard]] rhi::RasterStatus Publish(rhi::DeviceHandle device,
                                            const RenderGraphExternalInputDescription& description) noexcept;
    /// Readiness of the uploaded storage; NotReady for an empty owner. Bind a publication only when this is Ready.
    [[nodiscard]] rhi::RasterStatus GetStatus() const noexcept;
    /// Whether Publish succeeded for this owner, or for the owner it was copied from.
    [[nodiscard]] bool IsPublished() const noexcept;
    /// Records the shader may load; zero for an empty set or an empty owner.
    [[nodiscard]] foundation::usize GetActiveCount() const noexcept;
    /// Declared record capacity; zero for an empty owner.
    [[nodiscard]] foundation::usize GetCapacity() const noexcept;
    /// Producer revision; zero for an empty owner.
    [[nodiscard]] foundation::uint64 GetRevision() const noexcept;
    /// Drop this owner's share. Graphs that bound the publication keep reading it.
    void Reset() noexcept;

private:
    friend class WorldPreparation;
    [[nodiscard]] rhi::RasterStatus
    create(rhi::DeviceHandle device, const RenderGraphExternalInputDescription& description, bool isGpuOutput) noexcept;
    friend class RenderGraph;
    friend class RenderGraphActivation;
    foundation::SharedPtr<internal::ExternalInputPublication> mPublication;
};
/// Cause of the latest rejected external input, so a host can name the input and its repair.
enum class RenderGraphExternalInputError : foundation::uint8
{
    None,             ///< No external input was rejected.
    UnknownInput,     ///< The graph declares no external input with this index or name.
    Missing,          ///< Update found an input without a publication. Publish one, or bind an empty set.
    Uninitialized,    ///< The publication is an empty owner. Publish its records first.
    NotReady,         ///< The publication's storage is still being validated. Retry when its GetStatus is Ready.
    DeviceMismatch,   ///< The publication belongs to another device, or that device was lost.
    TargetMismatch,   ///< The layout was generated for another shader target than the graph's backend.
    LayoutMismatch,   ///< The record type, stride or fields differ. Regenerate the producer's layout with the graph.
    CapacityMismatch, ///< The declared capacities differ. Use the capacity of the graph's declaration.
    StaleRevision,    ///< The publication's revision is not the one the caller expects. Publish the current records.
};
/// Latest external input rejection of a graph or an activation.
struct RenderGraphExternalInputRejection final
{
    RenderGraphExternalInputError Error = RenderGraphExternalInputError::None; ///< Cause, or None.
    /// Rejected input's index in the graph's plan, or ABSENT when none is identified.
    foundation::uint32 Input = content::render_graph_format::ABSENT;
    /// Compare cause and input.
    [[nodiscard]] bool operator==(const RenderGraphExternalInputRejection&) const noexcept = default;
};
/// Copied description of one external input and the publication that the next Update binds.
struct RenderGraphExternalInputState final
{
    foundation::BorrowedView<const char> Name; ///< Qualified resource name; borrowed until the graph is reset.
    foundation::usize Stride = 0;              ///< Declared record size in bytes.
    foundation::usize Capacity = 0;            ///< Declared record capacity.
    bool IsBound = false;                      ///< Whether a publication was accepted.
    bool IsPlaceholder = false;                ///< Whether that publication is BindEmptyExternalInputs' empty set.
    foundation::usize ActiveCount = 0;         ///< Active records of the accepted publication.
    foundation::uint64 Revision = 0;           ///< Revision of the accepted publication; zero for a placeholder.
};
} // namespace ludus::graphics::renderer
