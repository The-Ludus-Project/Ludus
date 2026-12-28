#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/content/render_graph_format/cpu_artifact.h>

#include <ludus/graphics/render_graph_cpu/status.hpp>

namespace ludus::graphics::render_graph_cpu
{
extern "C" {
/// @brief Range entry point of a compiled kernel: a CpuGroupRange, unused entry parameters and the globals block.
using CpuKernelFunction = void (*)(void* groupRange, void* entryParametersOrNull, void* globals);
/// @brief Return and clear the calling thread's checked access failures (CPU_KERNEL_FAILURE_SYMBOL).
using CpuKernelFailureFunction = foundation::uint32 (*)();
}

/// @brief Native entry points of one kernel.
///
/// The caller resolves them from a library that its deployment authenticated. This module never opens a library and
/// cannot establish trust: a hostile pointer runs with the full rights of the process.
/// @warning The library must stay loaded, and both functions callable, until the last Execute that uses the kernel
/// returns.
struct CpuKernelEntryPoints final
{
    CpuKernelFunction MainOrNull = nullptr;                      ///< Exported program entry, for example `rgEntry`.
    CpuKernelFailureFunction TakeAccessFailuresOrNull = nullptr; ///< Export of the checked kernel prelude.
};

/// @brief Validated host layout and entry points of one compiled kernel. Immutable after Prepare; copies are allowed.
class CpuKernel final
{
public:
    /// @brief Decode and validate `layout.bin` and bind its entry points.
    /// @param layout Serialized CpuLayoutHeader, CpuParameterRecord and CpuStageFieldRecord entries. Not retained.
    /// @param entryPoints Both functions are required, so a kernel compiled without the checked prelude is rejected.
    /// @return Success, InvalidArgument for a missing function or invalid view, or InvalidLayout. A failure keeps the
    /// previous state.
    [[nodiscard]] CpuGraphStatus Prepare(foundation::BorrowedView<const foundation::uint8> layout,
                                         const CpuKernelEntryPoints& entryPoints) noexcept;

    /// @brief Return whether Prepare succeeded.
    [[nodiscard]] bool IsPrepared() const noexcept;
    /// @brief Return the validated header. LayoutDigest identifies the layout in a CpuDispatchRecord.
    [[nodiscard]] const content::render_graph_format::CpuLayoutHeader& GetHeader() const noexcept;
    /// @brief Return the parameters in binding order. The view lasts as long as this kernel.
    [[nodiscard]] foundation::BorrowedView<const content::render_graph_format::CpuParameterRecord>
    GetParameters() const noexcept;
    /// @brief Return the inputs, then the outputs, of a vertex or fragment kernel. Empty for a compute kernel. The view
    /// lasts as long as this kernel.
    [[nodiscard]] foundation::BorrowedView<const content::render_graph_format::CpuStageFieldRecord>
    GetStageFields() const noexcept;
    /// @brief Find a parameter by its shader name.
    /// @param name Null-terminated name.
    /// @param outIndex Binding index; unchanged when absent.
    /// @return Whether the name exists.
    [[nodiscard]] bool FindParameter(const char* name, foundation::uint32& outIndex) const noexcept;
    /// @brief Return the bound entry points.
    [[nodiscard]] const CpuKernelEntryPoints& GetEntryPoints() const noexcept;

private:
    using ParameterArray = foundation::StaticArray<content::render_graph_format::CpuParameterRecord,
                                                   content::render_graph_format::MAX_CPU_BINDINGS>;
    using FieldArray = foundation::StaticArray<content::render_graph_format::CpuStageFieldRecord,
                                               content::render_graph_format::MAX_CPU_STAGE_FIELDS>;

    content::render_graph_format::CpuLayoutHeader mHeader;
    ParameterArray mParameters{};
    FieldArray mFields{};
    CpuKernelEntryPoints mEntryPoints;
};
} // namespace ludus::graphics::render_graph_cpu
