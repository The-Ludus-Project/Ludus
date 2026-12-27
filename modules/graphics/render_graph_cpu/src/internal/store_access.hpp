#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/graphics/render_graph_cpu/resource_store.hpp>

namespace ludus::graphics::render_graph_cpu
{
/// Private plan operations of CpuResourceStore, used only by the executor on the owner thread.
///
/// Validation first records every version and lease of the plan (PlanRead, PlanWrite, PlanExport), so version capacity
/// and ordering failures precede the first kernel. Execution then consumes those leases. A plan ends either with every
/// lease consumed or with RollBackPlan.
struct CpuResourceStoreAccess final
{
    /// Validated facts of one resource that plan checks need.
    struct ResourceView final
    {
        CpuTextureDescription Texture;
        foundation::usize ByteExtent = 0;
        bool IsTexture = false;
    };

    [[nodiscard]] static bool IsInitialized(const CpuResourceStore& store) noexcept;
    /// Remember every resource's latest version as the rollback point.
    static void BeginPlan(CpuResourceStore& inoutStore) noexcept;
    [[nodiscard]] static bool
    FindResource(const CpuResourceStore& store, CpuResource resource, ResourceView& outView) noexcept;
    /// Lease a published version, or one that an earlier pass of the plan writes, for one use.
    [[nodiscard]] static CpuGraphStatus PlanRead(CpuResourceStore& inoutStore, CpuResourceVersion version) noexcept;
    /// Record the next version of a live resource, leased by its producing pass.
    [[nodiscard]] static CpuGraphStatus PlanWrite(CpuResourceStore& inoutStore, CpuResourceVersion version) noexcept;
    /// Lease a version that the plan writes until PublishExport.
    [[nodiscard]] static CpuGraphStatus PlanExport(CpuResourceStore& inoutStore, CpuResourceVersion version) noexcept;
    /// Data of a produced version. The pointer stays valid while the version has a lease.
    [[nodiscard]] static foundation::uint8* GetData(const CpuResourceStore& store, CpuResourceVersion version) noexcept;
    /// Give a planned version its storage, holding a copy of source or zeros for CPU_NO_VERSION. A source whose only
    /// lease belongs to this use hands over its storage instead.
    [[nodiscard]] static CpuGraphStatus
    BeginWrite(CpuResourceStore& inoutStore, CpuResourceVersion version, foundation::uint32 source) noexcept;
    /// End one planned use after every group range of its pass has returned.
    static void EndUse(CpuResourceStore& inoutStore, CpuResourceVersion version) noexcept;
    /// Turn one export lease into a caller lease.
    static void PublishExport(CpuResourceStore& inoutStore, CpuResourceVersion version) noexcept;
    /// Drop every plan lease and planned version, and make their numbers available again.
    static void RollBackPlan(CpuResourceStore& inoutStore) noexcept;
    /// Acquire zero-initialized working storage inside the store's byte budget.
    [[nodiscard]] static CpuGraphStatus
    AcquireScratch(CpuResourceStore& inoutStore, foundation::usize byteExtent, foundation::uint32& outBacking) noexcept;
    [[nodiscard]] static foundation::uint8* GetScratch(const CpuResourceStore& store,
                                                       foundation::uint32 backing) noexcept;
    static void ReleaseScratch(CpuResourceStore& inoutStore, foundation::uint32 backing) noexcept;

private:
    [[nodiscard]] static foundation::uint32 requireVersion(const CpuResourceStore& store,
                                                           CpuResourceVersion version) noexcept;
};
} // namespace ludus::graphics::render_graph_cpu
