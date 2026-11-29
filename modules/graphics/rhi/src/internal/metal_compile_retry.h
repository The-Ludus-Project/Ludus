#pragma once

#include <ludus/foundation/base/types.h>

#import <Metal/Metal.h>

namespace ludus::graphics::rhi::internal
{
/// Attempts a Metal compiler step (library compile or pipeline-state creation) makes before reporting failure.
inline constexpr foundation::uint32 METAL_COMPILE_ATTEMPTS = 2;

/// @brief True when a failed Metal compiler step should be attempted again.
///
/// Only code 2, MTLLibraryErrorInternal, qualifies: the compiler service failed without diagnosing the
/// source. The hosted runner reported it in the "CompilerError" domain, so the domain is not compared.
/// Batch 46122549102 lost the Slang-original optical kernel to "Compilation failed [CompilerError 2]" on a
/// hosted macOS runner, after three earlier processes in the same job had compiled that kernel. Source
/// errors (MTLLibraryErrorCompileFailure) and every other code fail at once, so a broken shader is never
/// compiled twice.
inline bool ShouldRetryMetalCompile(NSError* errorOrNull) noexcept
{
    return errorOrNull != nil && errorOrNull.code == MTLLibraryErrorInternal;
}

/// @brief Runs a Metal compiler step through `compile`, once more after a compiler service failure.
///
/// `compile(NSError**)` returns the `Object` (a library or pipeline state) or nil with its error. A nil
/// result is attempted again only when ShouldRetryMetalCompile accepts that error, at most
/// METAL_COMPILE_ATTEMPTS times in all, and `report()` runs before each repeated attempt. Every library
/// compile and pipeline-state creation of the Metal backend goes through this. Pipeline creation compiles the
/// GPU binary: an evidence run for batch 46221709158 failed it with "Compilation failed [CompilerError 2]"
/// in every optical test, while the library compiles before it succeeded.
/// @return The object, or nil with the last attempt's error in *outError.
template <typename Object, typename Compile, typename Report>
Object RetryMetalCompile(Compile&& compile, Report&& report, NSError** outError) noexcept
{
    *outError = nil;
    Object objectOrNull = nil;
    for (foundation::uint32 attempt = 0; attempt < METAL_COMPILE_ATTEMPTS && objectOrNull == nil; ++attempt)
    {
        if (attempt > 0)
        {
            if (ShouldRetryMetalCompile(*outError) == false)
            {
                break;
            }
            report();
            *outError = nil;
        }
        objectOrNull = compile(outError);
    }
    return objectOrNull;
}
} // namespace ludus::graphics::rhi::internal
