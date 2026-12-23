#pragma once

#include <ludus/foundation/base/config.h>

#import <Metal/Metal.h>

namespace ludus::graphics::rhi::internal
{
/// @brief Sets the floating-point mode of a Metal compute library: safe math, without fast-math rewrites.
///
/// Thanks to Apple, "MTLCompileOptions.mathMode" and "MTLMathMode", Metal documentation:
/// https://developer.apple.com/documentation/metal/mtlcompileoptions/mathmode.
/// Compute libraries disable Metal's default fast math. With fast or relaxed math, the merged render-graph
/// ray kernels lost private values of whole SIMD groups at random on an Apple M5, although their MSL is well
/// defined: wave exports returned exact zeros and a closure program read a zeroed register. The repetition
/// test in wave_scene_graph_tests.cpp exposed it in every run; safe math removed it in thousands of captures.
/// Safe math still contracts a*b + c written as one MSL expression. Render stages keep fast math.
/// See docs/architecture/renderer-systems.md#metal-compute-floating-point.
inline void ConfigureMetalComputeMath(MTLCompileOptions* options) noexcept
{
#if defined(LUDUS_PLATFORM_MACOS)
    if (@available(macOS 15.0, *)) // ludus-style: magic-number Metal mathMode availability version
    {
        options.mathMode = MTLMathModeSafe;
    }
#    if __MAC_OS_X_VERSION_MIN_REQUIRED < 150000
    else
    {
        options.fastMathEnabled = NO;
    }
#    endif
#else
    // A run-time version check needs Clang's iOS runtime library, which the pinned toolchain does not ship.
    options.fastMathEnabled = NO;
#endif
}

/// @brief Sets the optimization level of a Metal compute library: optimize for size.
///
/// Thanks to Apple, "MTLCompileOptions.optimizationLevel" and "MTLLibraryOptimizationLevel", Metal documentation:
/// https://developer.apple.com/documentation/metal/mtlcompileoptions/optimizationlevel.
/// macOS's jetsam table (/System/Library/LaunchDaemons/com.apple.jetsamproperties.Mac.plist) gives
/// com.apple.MTLCompilerService a 500 MB soft memory limit, which jetsam enforces under memory pressure. At the
/// default level, the reference optical kernel's pipeline compile peaked at 451-538 MB in the compiler service on an
/// Apple M5, and on hosted 7 GB macOS runners it failed with "Compilation failed [CompilerError 2]", the service's
/// internal error, on every attempt (batch 46349958975). Compiled for size it peaked at 339-370 MB, and its
/// transport dispatch time did not change measurably. The level changes output bits, so every compute library
/// uses it. See docs/architecture/renderer-systems.md#metal-compute-compile-memory.
inline void ConfigureMetalComputeOptimization(MTLCompileOptions* options) noexcept
{
    options.optimizationLevel = MTLLibraryOptimizationLevelSize;
}

/// @brief Configures the compile options of every Metal compute library: safe math, optimized for size.
inline void ConfigureMetalComputeLibrary(MTLCompileOptions* options) noexcept
{
    ConfigureMetalComputeMath(options);
    ConfigureMetalComputeOptimization(options);
}
} // namespace ludus::graphics::rhi::internal
