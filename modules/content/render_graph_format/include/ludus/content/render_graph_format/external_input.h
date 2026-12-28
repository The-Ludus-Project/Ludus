#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/content/render_graph_format/runtime_package.h>

/// @file
/// Versioned external input records shared by the graph compiler, host producers and Renderer.
/// An external input is a named, read-only collection of one record type that a graph reads and a host publishes.
/// The records stay outside the graph's own resources, so no pass can write one.
namespace ludus::content::render_graph_format
{
/// External input contract written in each ExternalInput::Version; the loader rejects every other value.
inline constexpr foundation::uint32 EXTERNAL_INPUT_VERSION = 1;
/// Largest stride of one external record in bytes, a positive multiple of four.
inline constexpr foundation::uint32 MAX_EXTERNAL_INPUT_STRIDE = MAX_RAY_BUFFER_BYTES;

/// Words that precede the records of an external input in its storage buffer. Data and count share one allocation, so
/// a pass cannot observe the records of one publication with the count of another. Written little-endian.
struct ExternalInputHeader final
{
    foundation::uint32 ActiveCount = 0;  ///< Records the shader may load; at most Capacity.
    foundation::uint32 Capacity = 0;     ///< Declared record capacity of the publication.
    foundation::uint32 RevisionLow = 0;  ///< Low word of the publication's revision.
    foundation::uint32 RevisionHigh = 0; ///< High word of the publication's revision.
};
static_assert(sizeof(ExternalInputHeader) == RAY_BUFFER_WORD_BYTES);

/// One external input that a cooked configuration reads. Pass::ExternalInputs indexes this table.
struct ExternalInput final
{
    foundation::uint32 Version = 0; ///< EXTERNAL_INPUT_VERSION.
    foundation::uint32 Stride = 0;  ///< Record size in bytes with tail padding, a positive multiple of four.
    foundation::uint32 Count = 0;   ///< Declared record capacity, positive; what the shader's GetCount returns.
    /// Bit ShaderTarget is set for each target the graph was cooked for; the others have no digest.
    foundation::uint32 TargetMask = 0;
    /// SHA-256 of the contract version, record type, stride and field layout for each target. Graphs that read the
    /// same record have equal digests, so they can share one publication.
    foundation::uint8 LayoutDigests[SHADER_TARGET_COUNT][IDENTITY_BYTES]{};
};
/// Whether a target is in the input's cooked set.
[[nodiscard]] LUDUS_INLINE constexpr bool HasExternalInputTarget(const ExternalInput& input,
                                                                 ShaderTarget target) noexcept
{
    const foundation::uint32 index = static_cast<foundation::uint32>(target);
    return index < SHADER_TARGET_COUNT && (input.TargetMask & (foundation::uint32{1} << index)) != 0;
}
/// Bytes of a buffer that holds the header and every record of the declared capacity, rounded up to one uint4.
[[nodiscard]] LUDUS_INLINE constexpr foundation::uint64 GetExternalInputBytes(const ExternalInput& input) noexcept
{
    const foundation::uint64 bytes =
        sizeof(ExternalInputHeader) + foundation::uint64{input.Stride} * foundation::uint64{input.Count};
    return (bytes + RAY_BUFFER_WORD_BYTES - 1) / RAY_BUFFER_WORD_BYTES * RAY_BUFFER_WORD_BYTES;
}
/// Whether one row's version, target set, stride and capacity satisfy the contract.
[[nodiscard]] LUDUS_INLINE constexpr bool IsExternalInputAdmitted(const ExternalInput& input) noexcept
{
    constexpr foundation::uint32 KNOWN_TARGETS = (foundation::uint32{1} << SHADER_TARGET_COUNT) - 1;
    return input.Version == EXTERNAL_INPUT_VERSION && input.TargetMask != 0 &&
           (input.TargetMask & ~KNOWN_TARGETS) == 0 && input.Stride != 0 &&
           input.Stride % sizeof(foundation::uint32) == 0 && input.Stride <= MAX_EXTERNAL_INPUT_STRIDE &&
           input.Count != 0 && GetExternalInputBytes(input) <= MAX_RAY_BUFFER_BYTES;
}
/// Whether a pass's slots name table rows without gaps, and only a RayTracing pass that uses the compute kernel,
/// without visibility textures, names any.
/// @param pass Pass whose program, traversal and slots are checked.
/// @param inputCount Rows of the plan's external input table.
[[nodiscard]] LUDUS_INLINE constexpr bool AreExternalInputsAdmitted(const Pass& pass,
                                                                    foundation::usize inputCount) noexcept
{
    const foundation::uint32 count = GetExternalInputCount(pass);
    for (foundation::usize slot = 0; slot < MAX_PASS_EXTERNAL_INPUTS; ++slot)
    {
        const foundation::uint32 input = pass.ExternalInputs[slot];
        if ((slot < count) != (input != ABSENT) || (input != ABSENT && input >= inputCount))
        {
            return false;
        }
    }
    return count == 0 || (pass.Program == Technique::RayTracing && pass.Traversal != RayTraversal::HardwarePipeline &&
                          pass.Visibility == ABSENT);
}
} // namespace ludus::content::render_graph_format
