#pragma once

// Loads the kernels that build_kernels.py wrote to LUDUS_CPU_KERNEL_DIRECTORY.
#include "kernel_fixture.hpp"

#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>

namespace ludus::graphics::render_graph_cpu::tests
{
#if defined(__APPLE__)
inline constexpr const char* LIBRARY_NAME = "stage.dylib";
#else
inline constexpr const char* LIBRARY_NAME = "stage.so";
#endif

/// One output directory of build_kernels.py and its exported entry function.
struct CompiledProgram final
{
    const char* Name;
    const char* Entry = "rgEntry";
};

/// Loads one compiled kernel and unloads it after the last use.
class LoadedKernel final
{
public:
    CpuKernel Kernel;

    explicit LoadedKernel(const CompiledProgram& program)
    {
        const char* directoryOrNull = std::getenv("LUDUS_CPU_KERNEL_DIRECTORY");
        REQUIRE(directoryOrNull != nullptr);
        char path[1024] = {};
        REQUIRE(std::snprintf(path, sizeof(path), "%s/%s/layout.bin", directoryOrNull, program.Name) <
                static_cast<int>(sizeof(path)));
        std::FILE* fileOrNull = std::fopen(path, "rb");
        REQUIRE(fileOrNull != nullptr);
        uint8 layout[8192] = {};
        const usize layoutBytes = std::fread(layout, 1, sizeof(layout), fileOrNull);
        REQUIRE(std::fclose(fileOrNull) == 0);
        REQUIRE(std::snprintf(path, sizeof(path), "%s/%s/%s", directoryOrNull, program.Name, LIBRARY_NAME) <
                static_cast<int>(sizeof(path)));
        mLibraryOrNull = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        REQUIRE(mLibraryOrNull != nullptr);
        CpuKernelEntryPoints entryPoints;
        entryPoints.MainOrNull = reinterpret_cast<CpuKernelFunction>(dlsym(mLibraryOrNull, program.Entry));
        entryPoints.TakeAccessFailuresOrNull =
            reinterpret_cast<CpuKernelFailureFunction>(dlsym(mLibraryOrNull, CPU_KERNEL_FAILURE_SYMBOL));
        REQUIRE(Kernel.Prepare({layout, layoutBytes}, entryPoints) == CpuGraphStatus::Success);
    }
    LoadedKernel(const LoadedKernel&) = delete;
    LoadedKernel& operator=(const LoadedKernel&) = delete;
    LoadedKernel(LoadedKernel&&) = delete;
    LoadedKernel& operator=(LoadedKernel&&) = delete;
    ~LoadedKernel()
    {
        if (mLibraryOrNull != nullptr)
        {
            dlclose(mLibraryOrNull);
        }
    }

    /// Place a binding at its reflected position, so a test does not depend on declaration order.
    void Bind(CpuPassBinding (&outBindings)[MAX_CPU_BINDINGS], const char* name, const CpuPassBinding& binding) const
    {
        uint32 index = 0;
        REQUIRE(Kernel.FindParameter(name, index) == true);
        outBindings[index] = binding;
    }

    [[nodiscard]] CpuPass MakePass(const CpuPassBinding (&bindings)[MAX_CPU_BINDINGS], const GroupExtent& groups) const
    {
        return tests::MakePass(Kernel, {bindings, Kernel.GetParameters().GetSize()}, groups);
    }

private:
    void* mLibraryOrNull = nullptr;
};
} // namespace ludus::graphics::render_graph_cpu::tests
