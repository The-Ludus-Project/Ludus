#pragma once

// Runs a compiled render graph fixture whose work-item pass writes one record per case, and reads the records back.
// Shared by the scene query and environment sampling GPU suites. Test-only.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <string_view>
#include <type_traits>

namespace ludus::graphics::renderer::testing
{
/// A compiled runtime package.
struct WorkItemPackage final
{
    std::string_view Directory;
    std::string_view File;
};

/// The scene that a work-item fixture reads. The caller keeps the described arrays alive for the run.
struct WorkItemScene final
{
    foundation::BorrowedView<const RenderGraphMesh> Meshes;
    foundation::BorrowedView<const RenderGraphItem> Items;
    const SceneShaderInputs* InputsOrNull = nullptr;
    foundation::uint64 SourceRevision = 1;
};

/// Create a device, render the package once and read its work-item pass's storage buffer.
/// @param isNative Request native ray queries, and skip the test when the adapter has none.
/// @param recordBytes Bytes of one record.
/// @param recordCount Work items of the pass, which identify it. The records must fit one default transfer slice.
[[nodiscard]] foundation::Array<foundation::uint8> RunWorkItemBytes(const WorkItemPackage& location,
                                                                    bool isNative,
                                                                    const WorkItemScene& scene,
                                                                    foundation::usize recordBytes,
                                                                    foundation::uint32 recordCount);

/// RunWorkItemBytes as records of the fixture's layout.
template <typename Record>
[[nodiscard]] foundation::Array<Record>
RunWorkItems(const WorkItemPackage& location, bool isNative, const WorkItemScene& scene, foundation::uint32 recordCount)
{
    static_assert(std::is_trivially_copyable_v<Record> == true);
    const foundation::Array<foundation::uint8> bytes =
        RunWorkItemBytes(location, isNative, scene, sizeof(Record), recordCount);
    foundation::Array<Record> records;
    REQUIRE(records.TryResize(recordCount) == true);
    REQUIRE(bytes.GetSize() == recordCount * sizeof(Record));
    std::memcpy(records.GetData(), bytes.GetData(), bytes.GetSize());
    return records;
}
} // namespace ludus::graphics::renderer::testing
