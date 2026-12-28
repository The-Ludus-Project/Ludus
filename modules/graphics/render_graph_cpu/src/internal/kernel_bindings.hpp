#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/content/render_graph_format/cpu_artifact.h>

#include <ludus/graphics/render_graph_cpu/binding.hpp>
#include <ludus/graphics/render_graph_cpu/kernel.hpp>

#include "store_access.hpp"
#include "texture_view.hpp"

namespace ludus::graphics::render_graph_cpu::internal
{
/// Check one binding per host-bound parameter of a kernel and lease the versions that it reads.
/// @param outFailedBinding Rejected binding, or CPU_NO_INDEX.
[[nodiscard]] CpuGraphStatus PlanKernelReads(CpuResourceStore& inoutStore,
                                             const CpuKernel& kernel,
                                             foundation::BorrowedView<const CpuPassBinding> bindings,
                                             foundation::uint32& outFailedBinding) noexcept;

/// Record the versions that checked bindings write. Call it after every read of the pass has been planned, so a pass
/// cannot read a version that it writes.
[[nodiscard]] CpuGraphStatus PlanKernelWrites(CpuResourceStore& inoutStore,
                                              foundation::BorrowedView<const CpuPassBinding> bindings,
                                              foundation::uint32& outFailedBinding) noexcept;

/// End every use of joined kernel calls, so their storage may be reused.
void EndKernelUses(CpuResourceStore& inoutStore, foundation::BorrowedView<const CpuPassBinding> bindings) noexcept;

/// Global parameter block of one kernel.
using GlobalBlock = foundation::StaticArray<foundation::uint8, content::render_graph_format::MAX_CPU_GLOBAL_BYTES>;

#if defined(LUDUS_COMPILER_MSVC)
#    pragma warning(push)
// C4324 describes the deliberate padding that aligns the global parameter block for the kernel.
#    pragma warning(disable : 4324)
#endif
/// Host objects of one bound kernel: its globals block, texture views and storage-texture working texels.
class BoundKernel final
{
public:
    explicit BoundKernel(CpuResourceStore& inoutStore) noexcept;
    BoundKernel(const BoundKernel&) = delete;
    BoundKernel& operator=(const BoundKernel&) = delete;
    BoundKernel(BoundKernel&&) = delete;
    BoundKernel& operator=(BoundKernel&&) = delete;
    ~BoundKernel() noexcept;

    /// Acquire output storage and fill every host-bound global slot. Bind once.
    [[nodiscard]] CpuGraphStatus Bind(const CpuKernel& kernel,
                                      foundation::BorrowedView<const CpuPassBinding> bindings,
                                      foundation::uint32& outFailedBinding) noexcept;
    /// Encode the working texels of storage textures into their new versions.
    void StoreTextures(const CpuKernel& kernel, foundation::BorrowedView<const CpuPassBinding> bindings) noexcept;

    [[nodiscard]] GlobalBlock& GetGlobals() noexcept;

private:
    [[nodiscard]] CpuGraphStatus bindParameter(const content::render_graph_format::CpuParameterRecord& parameter,
                                               const CpuPassBinding& binding,
                                               foundation::uint32 index) noexcept;
    [[nodiscard]] CpuGraphStatus bindStorageTexture(const content::render_graph_format::CpuParameterRecord& parameter,
                                                    const CpuResourceStoreAccess::ResourceView& resource,
                                                    const foundation::uint8* encoded,
                                                    foundation::uint32 index) noexcept;

    CpuResourceStore& mStore;
    alignas(content::render_graph_format::CPU_BINDING_ALIGNMENT) GlobalBlock mGlobals{};
    foundation::StaticArray<SampledTextureView, content::render_graph_format::MAX_CPU_BINDINGS> mSampledTextures{};
    foundation::StaticArray<StorageTextureView, content::render_graph_format::MAX_CPU_BINDINGS> mStorageTextures{};
    foundation::StaticArray<foundation::uint32, content::render_graph_format::MAX_CPU_BINDINGS> mScratch{};
};
#if defined(LUDUS_COMPILER_MSVC)
#    pragma warning(pop)
#endif

/// Write a parameter's address into a globals block. Only a buffer slot also holds an element count.
void StoreGlobalSlot(GlobalBlock& inoutGlobals,
                     const content::render_graph_format::CpuParameterRecord& parameter,
                     const void* address,
                     foundation::usize count = 0) noexcept;
} // namespace ludus::graphics::render_graph_cpu::internal
