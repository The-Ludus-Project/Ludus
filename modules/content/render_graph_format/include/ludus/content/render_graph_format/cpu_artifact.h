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
/// Version of the CPU artifact package metadata schema (`plan.json`). Version 2 adds `layout.bin` to each program.
/// Version 3 adds the fixed state and attachments of each raster pass.
inline constexpr foundation::uint32 CPU_ARTIFACT_VERSION = 3;
/// Version of the private host-call adapter ABI between Ludus and compiled kernels. Version 3 requires group-local
/// scratch and phased execution for synchronized compute kernels. Version 4 adds a coverage result to fragment kernels
/// and identifies the stage buffers of vertex and fragment kernels. Rebuild older CPU packages.
inline constexpr foundation::uint32 CPU_ADAPTER_VERSION = 4;
/// Version of CpuDispatchRecord and CpuBufferDescriptor.
inline constexpr foundation::uint32 CPU_DISPATCH_VERSION = 1;
/// Number of spatial axes in a workgroup launch range (X, Y, Z).
inline constexpr foundation::uint32 CPU_GROUP_RANGE_DIMENSIONS = 3;
/// Maximum number of typed resource bindings in one CPU dispatch record.
inline constexpr foundation::uint32 MAX_CPU_BINDINGS = 32;
/// Maximum size of one compiled CPU stage artifact (matches MAX_ARTIFACT_BYTES).
inline constexpr foundation::usize MAX_CPU_ARTIFACT_BYTES = MAX_ARTIFACT_BYTES;
/// First word of a serialized CPU kernel layout (`layout.bin`), "LCKL" read as a little-endian integer.
inline constexpr foundation::uint32 CPU_LAYOUT_MAGIC = 0x4C4B434CU;
/// Version of CpuLayoutHeader, CpuParameterRecord and CpuStageFieldRecord. Version 2 adds the stage and its fields.
inline constexpr foundation::uint32 CPU_LAYOUT_VERSION = 2;
/// Fixed UTF-8 name capacity of one parameter, including at least one terminating zero byte.
inline constexpr foundation::usize CPU_PARAMETER_NAME_BYTES = 64;
/// Serialized size of CpuLayoutHeader.
inline constexpr foundation::usize CPU_LAYOUT_HEADER_BYTES = 76;
/// Serialized size of one CpuParameterRecord.
inline constexpr foundation::usize CPU_PARAMETER_RECORD_BYTES = 96;
/// Serialized size of one CpuStageFieldRecord.
inline constexpr foundation::usize CPU_STAGE_FIELD_RECORD_BYTES = 20;
/// Numbered locations of one stage input or output.
inline constexpr foundation::uint32 MAX_CPU_STAGE_LOCATIONS = 16;
/// Fields of one stage input or output: every numbered location and the position.
inline constexpr foundation::uint32 MAX_CPU_STAGE_INTERFACE_FIELDS = MAX_CPU_STAGE_LOCATIONS + 1U;
/// Most CpuStageFieldRecord entries of one kernel, a full input and a full output.
inline constexpr foundation::uint32 MAX_CPU_STAGE_FIELDS = 2U * MAX_CPU_STAGE_INTERFACE_FIELDS;
/// Largest element stride of a stage input or output, MAX_CPU_STAGE_INTERFACE_FIELDS four-component values.
inline constexpr foundation::uint32 MAX_CPU_STAGE_STRIDE = MAX_CPU_STAGE_INTERFACE_FIELDS * 16U;
/// Size of CpuGroupRange in the host kernel ABI.
inline constexpr foundation::usize CPU_GROUP_RANGE_BYTES = 24;
/// Size of CpuBufferDescriptor in the host kernel ABI.
inline constexpr foundation::usize CPU_BUFFER_DESCRIPTOR_BYTES = 40;
/// Size of CpuDispatchRecord in the host kernel ABI.
inline constexpr foundation::usize CPU_DISPATCH_RECORD_BYTES = 72;
/// Largest global parameter block of one kernel: MAX_CPU_BINDINGS pointer-and-count slots.
inline constexpr foundation::uint32 MAX_CPU_GLOBAL_BYTES = 512;
/// Byte alignment required of every bound buffer range, and provided by every host allocation.
inline constexpr foundation::uint32 CPU_BINDING_ALIGNMENT = 16;
/// Readable and writable bytes that the host keeps past every buffer allocation. A checked raw-buffer access wider
/// than its binding is recorded as a failure and redirected inside this padding. The kernel prelude rejects wider
/// raw element types when it is compiled.
inline constexpr foundation::usize CPU_BUFFER_GUARD_BYTES = 256;
/// Largest texture components of one shader-visible texel.
inline constexpr foundation::uint32 MAX_CPU_TEXEL_COMPONENTS = 4;
/// Exported symbol that returns and clears the calling thread's checked access failures.
inline constexpr const char* CPU_KERNEL_FAILURE_SYMBOL = "LudusCpuTakeAccessFailures";

/// Access mode for a buffer bound to a CPU shader dispatch.
// NOLINTNEXTLINE(performance-enum-size): versioned ABI records use explicit 32-bit widths.
enum class CpuResourceAccess : foundation::uint32
{
    Read = 0,      ///< Read-only structured buffer view.
    ReadWrite = 1, ///< Read/write structured buffer view.
    Constant = 2,  ///< Read-only host-layout constant buffer.
};

/// Global resource shape of one reflected kernel parameter.
// NOLINTNEXTLINE(performance-enum-size): versioned ABI records use explicit 32-bit widths.
enum class CpuParameterKind : foundation::uint32
{
    ConstantBuffer = 0,    ///< One pointer to a host-layout structure.
    StructuredBuffer = 1,  ///< Pointer and element count.
    ByteAddressBuffer = 2, ///< Pointer and byte count.
    Texture2D = 3,         ///< Sampled two-dimensional texture interface.
    StorageTexture2D = 4,  ///< Read/write two-dimensional texture interface.
    Sampler = 5,           ///< Opaque sampler state.
    StageInput = 6,        ///< Structured buffer of vertex or fragment inputs that the raster executor fills.
    StageOutput = 7,       ///< Structured buffer of vertex outputs or fragment colors that the raster executor reads.
    StageCoverage = 8,     ///< One word per fragment: zero after `discard`, else one.
};

/// Pipeline stage of a compiled kernel. Vertex and fragment kernels evaluate one element per workgroup.
// NOLINTNEXTLINE(performance-enum-size): versioned ABI records use explicit 32-bit widths.
enum class CpuStage : foundation::uint32
{
    Compute = 0,  ///< Authored compute program that a dispatch runs.
    Vertex = 1,   ///< Vertex function that reads StageInput and writes StageOutput.
    Fragment = 2, ///< Fragment function that reads StageInput and writes StageCoverage and an optional StageOutput.
};

/// Side of a stage that one field belongs to.
// NOLINTNEXTLINE(performance-enum-size): versioned ABI records use explicit 32-bit widths.
enum class CpuStageDirection : foundation::uint32
{
    Input = 0,  ///< Field of the StageInput element.
    Output = 1, ///< Field of the StageOutput element.
};

/// Evaluation of a field between the vertices of a primitive.
// NOLINTNEXTLINE(performance-enum-size): versioned ABI records use explicit 32-bit widths.
enum class CpuInterpolation : foundation::uint32
{
    None = 0,        ///< Vertex attribute, read once per vertex.
    Perspective = 1, ///< Perspective-correct interpolation.
    Flat = 2,        ///< Value of the primitive's first vertex.
    Position = 3,    ///< Clip position as a vertex output, pixel position as a fragment input.
};

/// Component representation of a shader-visible texel.
// NOLINTNEXTLINE(performance-enum-size): versioned ABI records use explicit 32-bit widths.
enum class CpuComponentType : foundation::uint32
{
    None = 0,    ///< The parameter is not a texture.
    Float32 = 1, ///< Filterable binary32 components.
    Uint32 = 2,  ///< Unsigned integer components.
};

/// Encoded host texture representation. Values match no RHI enumeration.
// NOLINTNEXTLINE(performance-enum-size): versioned ABI records use explicit 32-bit widths.
enum class CpuTextureFormat : foundation::uint32
{
    Unknown = 0,      ///< No declared storage format; any component-compatible texture binds.
    Rgba8Unorm = 1,   ///< Four normalized bytes, the default graph color encoding.
    Rgba16Float = 2,  ///< Four binary16 components, the HDR graph color encoding.
    Rgba32Float = 3,  ///< Four binary32 components.
    R32Float = 4,     ///< One binary32 component.
    R32Uint = 5,      ///< One unsigned 32-bit component.
    Rgba32Uint = 6,   ///< Four unsigned 32-bit components.
    Depth32Float = 7, ///< One binary32 depth value; sampled only.
};

/// Fixed prefix of a serialized CPU kernel layout. CpuParameterRecord entries follow in declaration order, then
/// CpuStageFieldRecord entries, inputs first. Every word little-endian; the structure documents the fields and is never
/// copied to or from a file.
struct CpuLayoutHeader final
{
    foundation::uint32 Magic = CPU_LAYOUT_MAGIC;             ///< Must equal CPU_LAYOUT_MAGIC.
    foundation::uint32 Version = CPU_LAYOUT_VERSION;         ///< Must equal CPU_LAYOUT_VERSION.
    foundation::uint32 AdapterVersion = CPU_ADAPTER_VERSION; ///< Must equal CPU_ADAPTER_VERSION.
    foundation::uint32 PointerBytes = 0;                     ///< Pointer width of the compiled kernel.
    foundation::uint32 ParameterCount = 0;                   ///< Following records; at most MAX_CPU_BINDINGS.
    foundation::uint32 GlobalBytes = 0;                      ///< Global parameter block size in bytes.
    foundation::uint32 GroupSize[CPU_GROUP_RANGE_DIMENSIONS] = {1, 1, 1}; ///< Compiled `numthreads` extents.
    CpuStage Stage = CpuStage::Compute;                                   ///< Stage that the kernel evaluates.
    foundation::uint32 FieldCount = 0;                                    ///< Stage fields; zero for a compute kernel.
    foundation::uint8 LayoutDigest[IDENTITY_BYTES] = {};                  ///< SHA-256 of the validated host layout.
};

/// One reflected global of a CPU kernel.
struct CpuParameterRecord final
{
    CpuParameterKind Kind = CpuParameterKind::ConstantBuffer; ///< Global resource shape.
    CpuResourceAccess Access = CpuResourceAccess::Read;       ///< Access that the kernel declares.
    foundation::uint32 GlobalOffset = 0;                      ///< Byte offset in the global parameter block.
    foundation::uint32 GlobalBytes = 0;                       ///< Slot size: one pointer, or a pointer and a count.
    /// Structure bytes of a constant buffer, element stride of a structured buffer, one for a raw buffer, else zero.
    foundation::uint32 ElementStride = 0;
    CpuComponentType Component = CpuComponentType::None;   ///< Texel component type; None unless a texture.
    foundation::uint32 ComponentCount = 0;                 ///< Texel components, 1 to 4; zero unless a texture.
    CpuTextureFormat Format = CpuTextureFormat::Unknown;   ///< Declared storage format, or Unknown.
    foundation::uint8 Name[CPU_PARAMETER_NAME_BYTES] = {}; ///< Zero-padded shader name.
};

/// One binary32 scalar or vector field of a stage input or output element.
struct CpuStageFieldRecord final
{
    CpuStageDirection Direction = CpuStageDirection::Input;  ///< Element that contains the field.
    CpuInterpolation Interpolation = CpuInterpolation::None; ///< Evaluation between vertices.
    foundation::uint32 Location = 0;       ///< Interface location below MAX_CPU_STAGE_LOCATIONS; zero for a position.
    foundation::uint32 ByteOffset = 0;     ///< Offset in the element, a multiple of four.
    foundation::uint32 ComponentCount = 0; ///< Components, 1 to 4; a position has four.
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

/// Return whether the raster executor, rather than a render graph, provides a parameter's storage.
LUDUS_INLINE constexpr bool IsCpuStageBuffer(CpuParameterKind kind) noexcept
{
    return kind == CpuParameterKind::StageInput || kind == CpuParameterKind::StageOutput ||
           kind == CpuParameterKind::StageCoverage;
}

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

static_assert(sizeof(CpuLayoutHeader) == CPU_LAYOUT_HEADER_BYTES, "CpuLayoutHeader ABI size changed.");
static_assert(sizeof(CpuParameterRecord) == CPU_PARAMETER_RECORD_BYTES, "CpuParameterRecord ABI size changed.");
static_assert(sizeof(CpuStageFieldRecord) == CPU_STAGE_FIELD_RECORD_BYTES, "CpuStageFieldRecord ABI size changed.");
static_assert(sizeof(CpuGroupRange) == CPU_GROUP_RANGE_BYTES, "CpuGroupRange ABI size changed.");
static_assert(sizeof(CpuBufferDescriptor) == CPU_BUFFER_DESCRIPTOR_BYTES, "CpuBufferDescriptor ABI size changed.");
static_assert(sizeof(CpuDispatchRecord) == CPU_DISPATCH_RECORD_BYTES, "CpuDispatchRecord ABI size changed.");
} // namespace ludus::content::render_graph_format
