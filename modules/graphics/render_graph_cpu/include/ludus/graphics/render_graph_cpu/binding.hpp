#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/graphics/render_graph_cpu/resource_store.hpp>
#include <ludus/graphics/render_graph_cpu/texture.hpp>

namespace ludus::graphics::render_graph_cpu
{
/// @brief Resource, versions and range bound to one kernel parameter.
///
/// Bindings follow the kernel's parameter order. A read-only or constant parameter names ReadVersion. A read/write
/// parameter names the WriteVersion it produces, and either the ReadVersion whose contents it starts from or
/// CPU_NO_VERSION for zeroed contents. A sampler parameter uses only Sampler.
struct CpuPassBinding final
{
    CpuResource Resource = {};                        ///< Bound resource; default for a sampler.
    foundation::uint32 ReadVersion = CPU_NO_VERSION;  ///< Contents visible when the pass starts.
    foundation::uint32 WriteVersion = CPU_NO_VERSION; ///< Version that the pass produces.
    foundation::usize ByteOffset = 0;   ///< Buffer range start, a multiple of CPU_BINDING_ALIGNMENT; zero for textures.
    foundation::usize ByteExtent = 0;   ///< Buffer range size; zero selects the rest of the buffer.
    CpuSamplerDescription Sampler = {}; ///< State of a sampler parameter.
};

/// @brief Cooperative cancellation polled between bounded units of work.
struct CpuCancellation final
{
    /// Return true to stop. Every worker may call it at the same time.
    bool (*IsRequestedOrNull)(void* contextOrNull) noexcept = nullptr;
    void* ContextOrNull = nullptr; ///< Borrowed until Execute returns.
};
} // namespace ludus::graphics::render_graph_cpu
