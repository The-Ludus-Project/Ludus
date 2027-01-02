#pragma once

// Immutable GPU publication of World Data (WD4). The design is in
// docs/architecture/render-graph-authoring.md#publish-a-consistent-render and the host guide in
// docs/development/render-graph-world-data.md#publish-world-data-across-frames-in-flight.

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>

#include <ludus/content/identity_records/world_query.h>
#include <ludus/content/render_graph_format/external_input.h>
#include <ludus/graphics/renderer/external_input.hpp>
#include <ludus/graphics/rhi/raster.h>
#include <ludus/runtime/render_script_staging/world_record.hpp>
#include <ludus/runtime/world_data/session.hpp>

#include <string_view>

namespace ludus::runtime::world_data
{
namespace internal
{
/// @cond INTERNAL
struct StreamLease;
struct SnapshotAccess;
/// @endcond
} // namespace internal

/// First 16 bytes of every published storage buffer, written little-endian before the packed records.
/// The count shares the allocation with the records, so a reader cannot pair one version's count with another's rows.
using WorldDataBufferHeader = content::render_graph_format::ExternalInputHeader;
/// Words of WorldDataBufferHeader, for shaders that read a buffer as 32-bit words.
inline constexpr usize WORLD_DATA_HEADER_WORDS = 4;
/// Byte offset of the first record in a published buffer.
inline constexpr usize WORLD_DATA_RECORDS_OFFSET = sizeof(WorldDataBufferHeader);
static_assert(WORLD_DATA_RECORDS_OFFSET == WORLD_DATA_HEADER_WORDS * sizeof(uint32));

/// Scene inputs that a snapshot admits together with its records.
enum class WorldSceneInput : uint8
{
    Visibility, ///< Geometry that visibility and ray queries read.
    Light,      ///< Light parameters outside the record arrays.
    Sensor,     ///< Camera or detector.
};
/// Number of WorldSceneInput values.
inline constexpr usize WORLD_SCENE_INPUT_COUNT = 3;

/// Base of a host type that owns the resources behind one scene input version, such as an acceleration
/// structure. Snapshots share ownership, so the resources outlive every view and capture that reads them.
class WorldSceneInputResource
{
protected:
    /// Destroyed through the shared owner of the complete type.
    ~WorldSceneInputResource() = default;
};

/// One version of a scene input and the World revisions it represents.
struct WorldSceneInputVersion final
{
    /// Host version, or zero while the host still prepares it.
    uint64 Version = 0;
    /// First committed World revision that this version represents.
    uint64 FirstRevision = 0;
    /// Last committed World revision that this version represents.
    uint64 LastRevision = 0;
    /// Optional owner of the resources behind the version.
    foundation::SharedPtr<const WorldSceneInputResource> Resource;
};

/// One published record array. Valid while its snapshot is owned.
struct WorldDataBufferView final
{
    /// Storage buffer: WorldDataBufferHeader, then ActiveCount records of Stride bytes. Import it with
    /// rhi::ImportGraphBuffer or bind it read-only. Release bindings when the snapshot is released, because the
    /// device refuses to reuse a bound buffer.
    graphics::rhi::BufferHandle Buffer;
    /// Allocated bytes, at least the header and the active records.
    usize ByteSize = 0;
    /// Rows that hold records.
    usize ActiveCount = 0;
    /// Declared maximum rows.
    usize Capacity = 0;
    /// Record size in bytes.
    usize Stride = 0;
    /// Layout that packed the records. Compare it with the shader's before binding.
    render_script_staging::WorldRecordKey LayoutKey;
    /// Record version, as in WorldDataRecords::Version.
    uint64 Version = 0;
    /// World activation that published the version.
    uint64 Activation = 0;
    /// Matched entities in ascending key order. Without expansion these are the active rows.
    BorrowedView<const content::identity_records::WorldQueryMember> Members;
    /// Whether the active rows are Elements instead of Members, as in WorldDataRecords::IsExpanded.
    bool IsExpanded = false;
    /// Identity of each active row of an expanded version. Member indexes Members.
    BorrowedView<const WorldElementRow> Elements;
};

/// Record arrays and scene inputs that represent one World revision. Nothing in it ever changes.
///
/// Hold one owner per view or capture and release it after the last graph that reads it was submitted. An owner pins
/// its buffers, so the publisher writes later versions elsewhere. Use the device owner thread.
class WorldDataSnapshot final : public graphics::renderer::RenderGraphExternalInputSnapshot
{
public:
    /// Construct an empty snapshot. WorldDataPublisher fills the ones it publishes.
    WorldDataSnapshot() noexcept = default;
    /// Snapshots are shared, never copied.
    WorldDataSnapshot(const WorldDataSnapshot&) = delete;
    /// Snapshots are shared, never copied.
    WorldDataSnapshot& operator=(const WorldDataSnapshot&) = delete;
    /// Release the buffers and scene inputs.
    ~WorldDataSnapshot() noexcept = default;

    /// Identity of the submission that this snapshot publishes. It increases with each publication.
    [[nodiscard]] uint64 GetId() const noexcept;
    /// Committed World revision that every input represents. Show it when the view is behind the World.
    [[nodiscard]] uint64 GetRevision() const noexcept;
    /// Number of record arrays.
    [[nodiscard]] usize GetStreamCount() const noexcept;
    /// One record array, or an empty view with Version zero for an unknown index.
    /// @param stream Declaration index in the session.
    [[nodiscard]] WorldDataBufferView GetStream(usize stream) const noexcept;
    /// Borrow the named graph input view of a published array. An unknown stream returns an empty view.
    /// Pass the owning snapshot to RenderGraphExternalInput::Import to keep this storage pinned across updates.
    [[nodiscard]] graphics::renderer::RenderGraphExternalInputView
    GetExternalInput(usize stream) const noexcept override;
    /// One scene input. Version zero means the publisher does not require it and the host supplied none.
    /// @param input Input to read.
    [[nodiscard]] const WorldSceneInputVersion& GetSceneInput(WorldSceneInput input) const noexcept;
    /// Find the row of an entity in one record array without expansion.
    /// @param stream Declaration index in the session.
    /// @param key Stable key.
    /// @param outRow Row index, unchanged when the entity has no row.
    /// @return Whether the entity has a row. Always false for an expanded version, so use FindRows there.
    [[nodiscard]] bool FindRow(usize stream, std::string_view key, usize& outRow) const noexcept;
    /// Find the consecutive rows of an entity in one record array.
    /// @param stream Declaration index in the session.
    /// @param key Stable key.
    /// @param outRows Rows of the entity, possibly none. Unchanged when the entity does not match.
    /// @return Whether the entity matches the query.
    [[nodiscard]] bool FindRows(usize stream, std::string_view key, WorldDataRange& outRows) const noexcept;
    /// Find the row of one element in an expanded record array.
    /// @param stream Declaration index in the session.
    /// @param element Source entity and element key.
    /// @param outRow Row index, unchanged when the element has no row.
    /// @return Whether the element has a row.
    [[nodiscard]] bool FindElement(usize stream, const WorldElementId& element, usize& outRow) const noexcept;

private:
    /// @cond INTERNAL
    friend struct internal::SnapshotAccess;
    graphics::rhi::DeviceHandle mDevice{};
    uint64 mId = 0;
    uint64 mRevision = 0;
    usize mStreamCount = 0;
    foundation::StaticArray<foundation::SharedPtr<const internal::StreamLease>, MAX_DECLARATIONS> mStreams{};
    foundation::StaticArray<WorldSceneInputVersion, WORLD_SCENE_INPUT_COUNT> mSceneInputs{};
    /// @endcond
};
} // namespace ludus::runtime::world_data
