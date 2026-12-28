#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/content/render_graph_format/cpu_artifact.h>

#include <ludus/graphics/render_graph_cpu/binding.hpp>
#include <ludus/graphics/render_graph_cpu/kernel.hpp>
#include <ludus/graphics/render_graph_cpu/resource_store.hpp>

/// @file
/// Host raster pass: the fixed-function stages around an authored vertex and fragment kernel.
///
/// Clip space, winding, depth range and pixel origin follow GraphicsRhi without depending on it: clip Y points up,
/// depth covers [0, 1] and pixel (0, 0) is the top-left one, sampled at its center.
namespace ludus::graphics::render_graph_cpu
{
/// @brief Most vertex streams of one draw.
inline constexpr foundation::uint32 MAX_CPU_VERTEX_STREAMS = 8;

/// @brief Red, green, blue and alpha.
inline constexpr foundation::uint32 CPU_COLOR_COMPONENT_COUNT = 4;

/// @brief Triangles that a draw removes by orientation.
enum class CpuCullMode : foundation::uint8
{
    None,  ///< Draw both faces.
    Back,  ///< Remove back faces.
    Front, ///< Remove front faces.
};

/// @brief Vertex order of a front face, seen in clip space with Y up.
enum class CpuFrontFace : foundation::uint8
{
    CounterClockwise, ///< The GraphicsRhi convention.
    Clockwise,        ///< The opposite order.
};

/// @brief Depth test of a new fragment against the stored depth.
enum class CpuDepthCompare : foundation::uint8
{
    Never,        ///< Reject every fragment.
    Less,         ///< Keep the first of equal depths.
    LessEqual,    ///< Keep the last of equal depths.
    Equal,        ///< Accept only the stored depth.
    Greater,      ///< Reversed-depth counterpart of Less.
    GreaterEqual, ///< Reversed-depth counterpart of LessEqual.
    Always,       ///< Accept every fragment.
};

/// @brief Combination of a fragment color with the stored color, in the attachment's encoding.
enum class CpuBlendMode : foundation::uint8
{
    Opaque,        ///< Replace the stored color.
    Premultiplied, ///< Add the stored color, scaled by one minus the fragment's alpha.
};

/// @brief Width of one index.
enum class CpuIndexFormat : foundation::uint8
{
    Uint16, ///< Two little-endian bytes.
    Uint32, ///< Four little-endian bytes.
};

/// @brief Fixed-function state of one draw. The defaults are the default graph pipeline state.
struct CpuRasterState final
{
    CpuCullMode Cull = CpuCullMode::None;                 ///< Faces to remove.
    CpuFrontFace Front = CpuFrontFace::CounterClockwise;  ///< Vertex order of a front face.
    CpuDepthCompare DepthCompare = CpuDepthCompare::Less; ///< Depth test.
    CpuBlendMode Blend = CpuBlendMode::Opaque;            ///< Color combination.
    bool ShouldWriteDepth = true; ///< Store the depth of accepted fragments; requires a written depth version.
};

/// @brief Pixels that clip-space [-1, 1] covers. Fragments outside it are not produced.
struct CpuRectangle final
{
    foundation::uint32 X = 0;      ///< Left pixel column.
    foundation::uint32 Y = 0;      ///< Top pixel row.
    foundation::uint32 Width = 0;  ///< Columns; nonzero.
    foundation::uint32 Height = 0; ///< Rows; nonzero.
};

/// @brief Color attachment: a one-level texture with filterable color components, never Depth32Float.
///
/// ReadVersion loads that version. CPU_NO_VERSION clears the whole attachment to ClearColor instead.
struct CpuColorAttachment final
{
    CpuResource Resource = {};                        ///< Attached texture.
    foundation::uint32 ReadVersion = CPU_NO_VERSION;  ///< Loaded contents, or CPU_NO_VERSION to clear.
    foundation::uint32 WriteVersion = CPU_NO_VERSION; ///< Version that the pass produces; required.
    foundation::StaticArray<foundation::float32, CPU_COLOR_COMPONENT_COUNT>
        ClearColor{}; ///< Finite clear value, red first.
};

/// @brief Depth attachment: a one-level Depth32Float texture.
///
/// A pass that names WriteVersion produces it from ReadVersion or from ClearDepth. A pass that names only ReadVersion
/// tests against that version and cannot write depth.
struct CpuDepthAttachment final
{
    CpuResource Resource = {};                        ///< Attached texture.
    foundation::uint32 ReadVersion = CPU_NO_VERSION;  ///< Loaded contents, or CPU_NO_VERSION to clear.
    foundation::uint32 WriteVersion = CPU_NO_VERSION; ///< Version that the pass produces, or CPU_NO_VERSION.
    foundation::float32 ClearDepth = 1;               ///< Clear value in [0, 1].
};

/// @brief One vertex buffer range.
struct CpuVertexStream final
{
    CpuResource Resource = {};                       ///< Buffer.
    foundation::uint32 ReadVersion = CPU_NO_VERSION; ///< Version to read; required.
    foundation::usize ByteOffset = 0;                ///< Offset of element zero, a multiple of four.
    foundation::uint32 Stride = 0;                   ///< Element bytes, a nonzero multiple of four.
    bool IsPerInstance = false;                      ///< Advance per instance instead of per vertex.
};

/// @brief Source of one binary32 vertex attribute.
struct CpuVertexAttribute final
{
    foundation::uint32 Location = 0;       ///< Input location of the vertex kernel.
    foundation::uint32 Stream = 0;         ///< Index in CpuRasterDraw::Streams.
    foundation::uint32 ByteOffset = 0;     ///< Offset inside an element, a multiple of four.
    foundation::uint32 ComponentCount = 0; ///< Components; must equal the kernel input's count.
};

/// @brief Optional index buffer range. A default resource draws consecutive vertices.
struct CpuIndexStream final
{
    CpuResource Resource = {};                       ///< Buffer, or default for a draw without indices.
    foundation::uint32 ReadVersion = CPU_NO_VERSION; ///< Version to read.
    foundation::usize ByteOffset = 0;                ///< Offset of index zero, a multiple of the index size.
    CpuIndexFormat Format = CpuIndexFormat::Uint32;  ///< Index width.
};

/// @brief One indexed or consecutive triangle-list draw. Every pointer and view is borrowed until Execute returns.
///
/// Bindings follow each kernel's parameter order without its StageInput, StageOutput and StageCoverage parameters,
/// which the executor provides. Raster kernels only read resources.
struct CpuRasterDraw final
{
    const CpuKernel* VertexOrNull = nullptr;   ///< Prepared vertex kernel; required.
    const CpuKernel* FragmentOrNull = nullptr; ///< Prepared fragment kernel; required.
    // Omittable in designated initialization, which -Wmissing-designated-field-initializers checks.
    // NOLINTBEGIN(readability-redundant-member-init)
    foundation::BorrowedView<const CpuPassBinding> VertexBindings = {};   ///< Host-bound vertex parameters.
    foundation::BorrowedView<const CpuPassBinding> FragmentBindings = {}; ///< Host-bound fragment parameters.
    foundation::BorrowedView<const CpuVertexStream> Streams = {};         ///< At most MAX_CPU_VERTEX_STREAMS streams.
    foundation::BorrowedView<const CpuVertexAttribute> Attributes = {};   ///< One source per vertex kernel input.
    // NOLINTEND(readability-redundant-member-init)
    CpuIndexStream Indices = {};          ///< Optional indices.
    foundation::uint32 VertexCount = 0;   ///< Indices, or consecutive vertices, to draw; a multiple of three.
    foundation::uint32 FirstVertex = 0;   ///< First index, or first consecutive vertex.
    foundation::int32 BaseVertex = 0;     ///< Added to every index; must be zero without indices.
    foundation::uint32 InstanceCount = 1; ///< Instances to draw.
    foundation::uint32 FirstInstance = 0; ///< First element of per-instance streams.
    CpuRasterState State = {};            ///< Fixed-function state.
};

/// @brief One raster pass. Attachments must have equal extents that contain the viewport.
struct CpuRasterPass final
{
    const CpuColorAttachment* ColorOrNull = nullptr; ///< Optional color attachment, borrowed until Execute returns.
    CpuDepthAttachment Depth = {};                   ///< Required depth attachment.
    CpuRectangle Viewport = {};                      ///< Nonempty target rectangle.
    // Omittable in designated initialization, which -Wmissing-designated-field-initializers checks.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    foundation::BorrowedView<const CpuRasterDraw> Draws = {}; ///< Draws in order; may be empty to only clear.
};
} // namespace ludus::graphics::render_graph_cpu
