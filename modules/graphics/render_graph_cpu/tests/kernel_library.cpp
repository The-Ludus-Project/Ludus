#include "kernel_library.hpp"

#include <ludus/content/render_graph_format/cpu_artifact.h>

#if defined(LUDUS_PLATFORM_WINDOWS)
#    include <bit>
#    include <windows.h>
#else
#    include <dlfcn.h>
#endif

namespace ludus::graphics::render_graph_cpu::tests
{
KernelLibrary::~KernelLibrary() noexcept
{
    if (mHandleOrNull != nullptr)
    {
#if defined(LUDUS_PLATFORM_WINDOWS)
        FreeLibrary(static_cast<HMODULE>(mHandleOrNull));
#else
        dlclose(mHandleOrNull);
#endif
    }
}

bool KernelLibrary::Open(const char* path) noexcept
{
    if (mHandleOrNull != nullptr)
    {
        return false;
    }
#if defined(LUDUS_PLATFORM_WINDOWS)
    mHandleOrNull = LoadLibraryA(path);
#else
    mHandleOrNull = dlopen(path, RTLD_NOW | RTLD_LOCAL);
#endif
    return mHandleOrNull != nullptr;
}

CpuKernelEntryPoints KernelLibrary::GetEntryPoints(const char* entry) const noexcept
{
    using content::render_graph_format::CPU_KERNEL_FAILURE_SYMBOL;
    CpuKernelEntryPoints entryPoints;
    if (mHandleOrNull != nullptr)
    {
#if defined(LUDUS_PLATFORM_WINDOWS)
        const HMODULE library = static_cast<HMODULE>(mHandleOrNull);
        entryPoints.MainOrNull = std::bit_cast<CpuKernelFunction>(GetProcAddress(library, entry));
        entryPoints.TakeAccessFailuresOrNull =
            std::bit_cast<CpuKernelFailureFunction>(GetProcAddress(library, CPU_KERNEL_FAILURE_SYMBOL));
#else
        entryPoints.MainOrNull = reinterpret_cast<CpuKernelFunction>(dlsym(mHandleOrNull, entry));
        entryPoints.TakeAccessFailuresOrNull =
            reinterpret_cast<CpuKernelFailureFunction>(dlsym(mHandleOrNull, CPU_KERNEL_FAILURE_SYMBOL));
#endif
    }
    return entryPoints;
}
} // namespace ludus::graphics::render_graph_cpu::tests
