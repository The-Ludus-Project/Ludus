#pragma once

// Loads one stage library that the CPU builder compiled, on macOS, Linux and Windows. Test-only: production code never
// opens a library here. The implementation has its own source, so that no test includes the Windows headers.
#include <ludus/graphics/render_graph_cpu/kernel.hpp>

namespace ludus::graphics::render_graph_cpu::tests
{
/// Library file of a program directory, as the CPU builder names it for this host.
#if defined(LUDUS_PLATFORM_WINDOWS)
inline constexpr const char* LIBRARY_NAME = "stage.dll";
#elif defined(LUDUS_PLATFORM_MACOS)
inline constexpr const char* LIBRARY_NAME = "stage.dylib";
#else
inline constexpr const char* LIBRARY_NAME = "stage.so";
#endif

/// Owns one loaded library. Unloads it after the last use of its entry points.
class KernelLibrary final
{
public:
    KernelLibrary() noexcept = default;
    KernelLibrary(const KernelLibrary&) = delete;
    KernelLibrary& operator=(const KernelLibrary&) = delete;
    ~KernelLibrary() noexcept;

    /// Load the library at an absolute path. Returns false when it is missing or incompatible, or when one is loaded.
    [[nodiscard]] bool Open(const char* path) noexcept;
    /// Look up a stage and its failure counter. A missing symbol stays null, which CpuKernel::Prepare rejects.
    [[nodiscard]] CpuKernelEntryPoints GetEntryPoints(const char* entry) const noexcept;

private:
    void* mHandleOrNull = nullptr;
};
} // namespace ludus::graphics::render_graph_cpu::tests
