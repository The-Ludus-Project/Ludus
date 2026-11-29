#pragma once

#include <ludus/foundation/base/types.h>

#import <Metal/Metal.h>

namespace ludus::graphics::rhi::internal
{
/// Metal library compiles a shader task attempts before reporting failure.
inline constexpr foundation::uint32 METAL_LIBRARY_COMPILE_ATTEMPTS = 2;

/// @brief True when a failed Metal library compile should be attempted again.
///
/// Only code 2, MTLLibraryErrorInternal, qualifies: the compiler service failed without diagnosing the
/// source. The hosted runner reported it in the "CompilerError" domain, so the domain is not compared.
/// Batch 46122549102 lost the Slang-original optical kernel to "Compilation failed [CompilerError 2]" on a
/// hosted macOS runner, after three earlier processes in the same job had compiled that kernel. Source
/// errors (MTLLibraryErrorCompileFailure) and every other code fail at once, so a broken shader is never
/// compiled twice.
inline bool ShouldRetryMetalLibraryCompile(NSError* errorOrNull) noexcept
{
    return errorOrNull != nil && errorOrNull.code == MTLLibraryErrorInternal;
}

/// @brief Compiles a Metal library through `compile`, once more after a compiler service failure.
///
/// `compile(NSError**)` returns the library or nil with its error. A nil result is compiled again only when
/// ShouldRetryMetalLibraryCompile accepts that error, at most METAL_LIBRARY_COMPILE_ATTEMPTS times in all, and
/// `report()` runs before each repeated attempt. Every library compile of the Metal backend goes through this:
/// batch 46221709158 lost the Slang-original optical kernel to "Compilation failed [CompilerError 2]" again,
/// in the synchronous ray-query program compile, which had no retry.
/// @return The library, or nil with the last attempt's error in *outError.
template <typename Compile, typename Report>
id<MTLLibrary> RetryMetalLibraryCompile(Compile&& compile, Report&& report, NSError** outError) noexcept
{
    *outError = nil;
    id<MTLLibrary> libraryOrNull = nil;
    for (foundation::uint32 attempt = 0; attempt < METAL_LIBRARY_COMPILE_ATTEMPTS && libraryOrNull == nil; ++attempt)
    {
        if (attempt > 0)
        {
            if (ShouldRetryMetalLibraryCompile(*outError) == false)
            {
                break;
            }
            report();
            *outError = nil;
        }
        libraryOrNull = compile(outError);
    }
    return libraryOrNull;
}
} // namespace ludus::graphics::rhi::internal
