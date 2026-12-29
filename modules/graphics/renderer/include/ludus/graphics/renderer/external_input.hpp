#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/content/render_graph_format/external_input.h>
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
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

/// One read-only array in an immutable GPU snapshot. The storage starts with an ExternalInputHeader in little-endian
/// order followed by the active records. ByteSize covers the actual allocation, which may hold fewer rows than
/// Capacity.
struct RenderGraphExternalInputView
{
    rhi::DeviceHandle Device{};                          ///< Device that owns Buffer.
    rhi::BufferHandle Buffer{};                          ///< Storage held by the snapshot, never written by a graph.
    foundation::usize ByteSize = 0;                      ///< Allocated bytes, aligned to a graph buffer word.
    content::render_graph_format::ShaderTarget Target{}; ///< Shader target of the generated layout.
    /// Digest from the same generated layout as Target.
    foundation::StaticArray<foundation::uint8, content::render_graph_format::IDENTITY_BYTES> LayoutDigest{};
    foundation::usize Stride = 0;      ///< Bytes per packed record.
    foundation::usize Capacity = 0;    ///< Declared maximum row count.
    foundation::usize ActiveCount = 0; ///< Rows readable through the named port.
    foundation::uint64 Revision = 0;   ///< Nonzero record version in the header.
    foundation::uint64 Activation = 0; ///< Nonzero producer generation within which revisions identify records.
};

/// Producer of immutable storage for RenderGraphExternalInput::Import. A shared owner must keep every reported
/// allocation and its contents unchanged until the last release. Access and release on the device owner thread.
class RenderGraphExternalInputSnapshot
{
public:
    /// Return the array at the producer's stream index, or an empty view for an unknown index.
    [[nodiscard]] virtual RenderGraphExternalInputView GetExternalInput(foundation::usize stream) const noexcept = 0;

protected:
    /// Destroy through the shared owner of the concrete snapshot.
    ~RenderGraphExternalInputSnapshot() = default;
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
    /// Share one snapshot stream without allocating another GPU buffer or uploading records.
    /// @param snapshot Owner of the complete, immutable storage. Graphs retain it independently of this object.
    /// @param stream Declaration index in the snapshot.
    /// @return Ready on success. NotReady while storage is pending, InvalidDescription for an empty owner, unknown
    /// stream or malformed view, CapacityExceeded for an oversized array, OutOfMemory or the device error otherwise.
    /// Only Ready replaces this publication. Retry a pending import between frames.
    [[nodiscard]] rhi::RasterStatus
    Import(const foundation::SharedPtr<const RenderGraphExternalInputSnapshot>& snapshot,
           foundation::usize stream) noexcept;
    /// Readiness of the uploaded storage; NotReady for an empty owner. Bind a publication only when this is Ready.
    [[nodiscard]] rhi::RasterStatus GetStatus() const noexcept;
    /// Whether Publish or Import succeeded for this owner, or for the owner it was copied from.
    [[nodiscard]] bool IsPublished() const noexcept;
    /// Records the shader may load; zero for an empty set or an empty owner.
    [[nodiscard]] foundation::usize GetActiveCount() const noexcept;
    /// Declared record capacity; zero for an empty owner.
    [[nodiscard]] foundation::usize GetCapacity() const noexcept;
    /// Producer revision; zero for an empty owner.
    [[nodiscard]] foundation::uint64 GetRevision() const noexcept;
    /// Producer activation of an imported array, or zero for an empty owner or a host upload.
    [[nodiscard]] foundation::uint64 GetActivation() const noexcept;
    /// Drop this owner's share. Graphs that bound the publication keep reading it.
    void Reset() noexcept;

private:
    friend class WorldPreparation;
    enum class DataSource : foundation::uint8
    {
        Host,
        Gpu,
        Placeholder,
    };
    [[nodiscard]] rhi::RasterStatus create(rhi::DeviceHandle device,
                                           const RenderGraphExternalInputDescription& description,
                                           DataSource source) noexcept;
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
    foundation::uint64 Activation = 0;         ///< Producer activation for an imported stream, zero otherwise.
};
} // namespace ludus::graphics::renderer
