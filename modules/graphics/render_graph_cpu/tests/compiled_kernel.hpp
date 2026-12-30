#pragma once

// Loads kernels that slangc compiled through the CPU builder and runs plans over them. Test-only. The CTest fixture
// that builds the kernels names their directory in LUDUS_CPU_KERNEL_DIRECTORY.
#include "kernel_fixture.hpp"
#include "kernel_library.hpp"

#include <ludus/foundation/threading/jobs.hpp>

#include <cstdio>
#include <cstdlib>

namespace ludus::graphics::render_graph_cpu::tests
{
/// One kernel directory of the CTest fixture and its exported entry function.
struct CompiledProgram final
{
    const char* Name;
    const char* Entry = "rgEntry";
};

/// One compiled kernel, loaded for the lifetime of this object.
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
        REQUIRE(mLibrary.Open(path) == true);
        REQUIRE(Kernel.Prepare({layout, layoutBytes}, mLibrary.GetEntryPoints(program.Entry)) ==
                CpuGraphStatus::Success);
    }
    LoadedKernel(const LoadedKernel&) = delete;
    LoadedKernel& operator=(const LoadedKernel&) = delete;
    LoadedKernel(LoadedKernel&&) = delete;
    LoadedKernel& operator=(LoadedKernel&&) = delete;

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
    KernelLibrary mLibrary;
};

/// Store, executor and optional workers of one run.
struct Harness final
{
    CpuResourceStore Store;
    CpuGraphExecutor Executor;
    foundation::threading::JobSystem Jobs;
    foundation::threading::JobSystem* JobSystemOrNull = nullptr;
    CpuExecutionReport Report;

    /// Unused storage is freed at once, so a sanitizer build detects a use after the last lease.
    explicit Harness(uint32 workerCount)
    {
        REQUIRE(Store.Initialize({ .MaxRetainedBytes = 0 }) == CpuGraphStatus::Success);
        REQUIRE(Executor.Initialize({ .GroupsPerRange = 3 }) == CpuGraphStatus::Success);
        if (workerCount != 0)
        {
            REQUIRE(Jobs.Initialize({ .WorkerCount = workerCount }) == foundation::threading::JobStatus::Ok);
            JobSystemOrNull = &Jobs;
        }
    }

    [[nodiscard]] CpuGraphStatus Run(BorrowedView<const CpuPass> passes, BorrowedView<const CpuResourceVersion> exports)
    {
        return Executor.Execute(Store,
                                { .Passes = passes, .Exports = exports, .JobSystemOrNull = JobSystemOrNull },
                                Report);
    }
};
} // namespace ludus::graphics::render_graph_cpu::tests
