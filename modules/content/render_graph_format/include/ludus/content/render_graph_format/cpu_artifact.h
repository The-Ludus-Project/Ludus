#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/content/render_graph_format/runtime_package.h>

/// @file
/// Versioned offline CPU artifact and host dispatch ABI contract.
///
/// The offline builder (`render_graph_cpu.py`) emits portable plan metadata
/// separately from host-specific shared libraries (`shader-sharedlib`). Every
/// record in this header uses fixed-width integers with no pointers, standard
/// library types or exceptions so host dispatch can validate bounds and layout
/// digests independently of compiler reflection. See
/// docs/architecture/render-graph-authoring.md, "Admission and native boundary".
namespace ludus::content::render_graph_format
{
/// Version of the CPU artifact package metadata schema (`plan.json`).
inline constexpr foundation::uint32 CPU_ARTIFACT_VERSION = 1;
/// Version of the private host-call adapter ABI between Ludus and compiled kernels.
inline constexpr foundation::uint32 CPU_ADAPTER_VERSION = 1;
/// Version of CpuDispatchRecord and CpuBufferDescriptor.
inline constexpr foundation::uint32 CPU_DISPATCH_VERSION = 1;
/// Number of spatial axes in a workgroup launch range (X, Y, Z).
inline constexpr foundation::uint32 CPU_GROUP_RANGE_DIMENSIONS = 3;
/// Maximum number of typed resource bindings in one CPU dispatch record.
inline constexpr foundation::uint32 MAX_CPU_BINDINGS = 32;
/// Maximum size of one compiled CPU stage artifact (matches MAX_ARTIFACT_BYTES).
inline constexpr foundation::usize MAX_CPU_ARTIFACT_BYTES = MAX_ARTIFACT_BYTES;

/// Access mode for a buffer bound to a CPU shader dispatch.
// NOLINTNEXTLINE(performance-enum-size): versioned ABI records use explicit 32-bit widths.
enum class CpuResourceAccess : foundation::uint32
{
    Read = 0,      ///< Read-only structured buffer view.
    ReadWrite = 1, ///< Read/write structured buffer view.
    Constant = 2,  ///< Read-only host-layout constant buffer.
};

/// Half-open three-dimensional workgroup range `[Start, End)` passed to a CPU kernel.
struct CpuGroupRange final
{
    foundation::uint32 Start[CPU_GROUP_RANGE_DIMENSIONS] = {0, 0, 0}; ///< Inclusive first workgroup coordinate.
    foundation::uint32 End[CPU_GROUP_RANGE_DIMENSIONS] = {0, 0, 0};   ///< Exclusive end workgroup coordinate.
};

/// Checked buffer descriptor carried inside a versioned dispatch record.
/// Contains logical indices and byte extents only; never holds a raw address.
struct CpuBufferDescriptor final
{
    foundation::uint32 ResourceIndex = 0;               ///< Index into the caller's leased resource table.
    CpuResourceAccess Access = CpuResourceAccess::Read; ///< Declared access contract for this binding.
    foundation::uint32 ElementStride = 0;               ///< Stride of one element in bytes (nonzero).
    foundation::uint32 Reserved = 0;                    ///< Must be zero for version 1.
    foundation::uint64 ElementCount = 0;                ///< Number of accessible elements.
    foundation::uint64 ByteOffset = 0;                  ///< Byte offset within the leased backing allocation.
    foundation::uint64 ByteExtent = 0;                  ///< Byte extent required for ElementCount * ElementStride.
};

/// Versioned header for one CPU kernel dispatch across the trusted host ABI boundary.
struct CpuDispatchRecord final
{
    foundation::uint32 Version = CPU_DISPATCH_VERSION;       ///< Must equal CPU_DISPATCH_VERSION.
    foundation::uint32 AdapterVersion = CPU_ADAPTER_VERSION; ///< Must equal CPU_ADAPTER_VERSION.
    CpuGroupRange Groups = {};                               ///< Half-open workgroup range to execute.
    foundation::uint32 BindingCount = 0;                     ///< Number of active CpuBufferDescriptor entries.
    foundation::uint32 Flags = 0;                            ///< Reserved flags; must be zero for version 1.
    foundation::uint8 LayoutDigest[IDENTITY_BYTES] = {};     ///< SHA-256 of the validated host reflection layout.
};

/// Return whether every axis of a half-open CPU group range is non-empty and ordered.
LUDUS_INLINE constexpr bool IsCpuGroupRangeValid(const CpuGroupRange& range) noexcept
{
    for (foundation::uint32 axis = 0; axis < CPU_GROUP_RANGE_DIMENSIONS; ++axis)
    {
        if (range.Start[axis] >= range.End[axis])
        {
            return false;
        }
    }
    return true;
}

/// Return whether a buffer descriptor has a valid access mode, nonzero stride and consistent extent.
LUDUS_INLINE constexpr bool IsCpuBufferDescriptorValid(const CpuBufferDescriptor& descriptor) noexcept
{
    if (descriptor.Reserved != 0 || descriptor.ElementStride == 0)
    {
        return false;
    }
    if (descriptor.Access != CpuResourceAccess::Read && descriptor.Access != CpuResourceAccess::ReadWrite &&
        descriptor.Access != CpuResourceAccess::Constant)
    {
        return false;
    }
    if (descriptor.ElementCount > (static_cast<foundation::uint64>(~foundation::uint64{0}) / descriptor.ElementStride))
    {
        return false;
    }
    const foundation::uint64 requiredBytes = descriptor.ElementCount * descriptor.ElementStride;
    return descriptor.ByteExtent == requiredBytes;
}

/// Return whether a dispatch record matches the pinned ABI version, group range and binding limit.
LUDUS_INLINE constexpr bool IsCpuDispatchRecordValid(const CpuDispatchRecord& record) noexcept
{
    return record.Version == CPU_DISPATCH_VERSION && record.AdapterVersion == CPU_ADAPTER_VERSION &&
           record.Flags == 0 && record.BindingCount <= MAX_CPU_BINDINGS && IsCpuGroupRangeValid(record.Groups) == true;
}

static_assert(sizeof(CpuGroupRange) == 24, "CpuGroupRange ABI size changed.");
static_assert(sizeof(CpuBufferDescriptor) == 40, "CpuBufferDescriptor ABI size changed.");
static_assert(sizeof(CpuDispatchRecord) == 72, "CpuDispatchRecord ABI size changed.");
} // namespace ludus::content::render_graph_format
