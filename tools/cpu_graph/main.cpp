// Installed SDK consumer. Only the CLI's freshly built, admitted kernels are loaded in this private directory.
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/cpu_graph.hpp>
#include <ludus/graphics/renderer/graph_capture_placement.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>

#include <cstdio>
#if defined(_WIN32)
#    include <bit>
#    include <windows.h>
#else
#    include <dlfcn.h>
#endif

namespace
{
using namespace ludus::foundation;
using namespace ludus::graphics::renderer;
using namespace ludus::graphics::render_graph_cpu;
using ludus::content::render_graph_format::CPU_KERNEL_FAILURE_SYMBOL;
using ludus::content::render_graph_format::CpuTextureFormat;

struct Stage final
{
    const char* Path;
    const char* Entry;
    BorrowedView<const uint8> Layout;
};
struct Output final
{
    uint32 Index;
    usize Bytes;
    const char* File;
};

#include "capture.hpp"

class Library final
{
public:
    Library() noexcept = default;
    Library(const Library&) = delete;
    Library& operator=(const Library&) = delete;
    ~Library() noexcept
    {
        if (mHandleOrNull != nullptr)
        {
#if defined(_WIN32)
            FreeLibrary(mHandleOrNull);
#else
            dlclose(mHandleOrNull);
#endif
        }
    }

    CpuGraphStatus Load(const Stage& stage, CpuKernel& outKernel) noexcept
    {
#if defined(_WIN32)
        mHandleOrNull = LoadLibraryA(stage.Path);
#else
        mHandleOrNull = dlopen(stage.Path, RTLD_NOW | RTLD_LOCAL);
#endif
        if (mHandleOrNull == nullptr)
        {
            return CpuGraphStatus::IncompatibleKernel;
        }
        CpuKernelEntryPoints entries;
#if defined(_WIN32)
        entries.MainOrNull = std::bit_cast<CpuKernelFunction>(GetProcAddress(mHandleOrNull, stage.Entry));
        entries.TakeAccessFailuresOrNull =
            std::bit_cast<CpuKernelFailureFunction>(GetProcAddress(mHandleOrNull, CPU_KERNEL_FAILURE_SYMBOL));
#else
        entries.MainOrNull = reinterpret_cast<CpuKernelFunction>(dlsym(mHandleOrNull, stage.Entry));
        entries.TakeAccessFailuresOrNull =
            reinterpret_cast<CpuKernelFailureFunction>(dlsym(mHandleOrNull, CPU_KERNEL_FAILURE_SYMBOL));
#endif
        return outKernel.Prepare(stage.Layout, entries);
    }

private:
#if defined(_WIN32)
    HMODULE mHandleOrNull = nullptr;
#else
    void* mHandleOrNull = nullptr;
#endif
};

CpuGraphStatus PrepareTriangle(BorrowedView<const CpuGraphOperation> operations, CpuRenderGraph& outGraph) noexcept
{
    constexpr usize CORNERS = 3;
    constexpr float32 RADIUS_WORLD = 0.75F;
    constexpr float32 EYE_Z_WORLD = 4;
    constexpr usize TRANSLATION_COLUMN = 3;
    constexpr StaticArray<math::Vector3, CORNERS> POSITIONS{
        {{-RADIUS_WORLD, -RADIUS_WORLD, 0}, {RADIUS_WORLD, -RADIUS_WORLD, 0}, {0, RADIUS_WORLD, 0}}};
    constexpr StaticArray<uint32, CORNERS> INDICES{{0, 1, 2}};
    uint32 materialBinding = 0;
    RenderGraphMesh mesh;
    mesh.Geometry = {POSITIONS.GetData(), CORNERS, INDICES.GetData(), CORNERS};
    mesh.MaterialBindings = {&materialBinding, 1};
    RenderGraphItem item;
    item.SourceId = 1;
    SceneShaderMaterial material;
    material.BaseColor = {1, 1, 1};
    RenderGraphSceneDescription scene;
    scene.Meshes = {&mesh, 1};
    scene.Items = {&item, 1};
    scene.Inputs.Materials = {&material, 1};
    scene.HasMaterialInterface = true;
    scene.SourceGeneration = 1;
    ViewDescription camera;
    camera.OrthographicCamera = true;
    camera.CameraPosition = {0, 0, EYE_Z_WORLD};
    camera.WorldToClip.Columns[2] = {0, 0, -0.5F / EYE_Z_WORLD, 0};
    camera.WorldToClip.Columns[TRANSLATION_COLUMN] = {0, 0, 0.5F, 1};
    return outGraph.Prepare(scene, camera, RESOURCES, operations);
}

CpuGraphStatus Capture(bool shouldValidateOnly) noexcept
{
    GraphCapturePlacement placement;
    const char* repairOrNull = placement.Prepare({REQUEST, REQUEST_SIZE});
    if (repairOrNull != nullptr)
    {
        const BorrowedView<const char> subject = placement.GetSubject();
        if (subject.IsEmpty() == false)
        {
            std::fwrite(subject.GetDataOrNull(), 1, subject.GetSize(), stderr);
            std::fputs(" · ", stderr);
        }
        std::fputs(repairOrNull, stderr);
        return CpuGraphStatus::InvalidArgument;
    }
    const BorrowedView<const uint8> inspection = placement.GetReport();
    if (inspection.IsEmpty() == false)
    {
        std::FILE* fileOrNull = std::fopen("execution.json", "wb");
        if (fileOrNull == nullptr)
        {
            return CpuGraphStatus::InvalidArgument;
        }
        const usize written = std::fwrite(inspection.GetDataOrNull(), 1, inspection.GetSize(), fileOrNull);
        if (std::fclose(fileOrNull) != 0 || written != inspection.GetSize())
        {
            return CpuGraphStatus::InvalidArgument;
        }
    }
    if (shouldValidateOnly == true)
    {
        return CpuGraphStatus::Success;
    }
    StaticArray<Library, KERNEL_COUNT> libraries{};
    Array<CpuKernel> kernels;
    Array<CpuGraphOperation> operations;
    if (kernels.TryResize(KERNEL_COUNT) == false || operations.TryResize(OPERATION_COUNT) == false)
    {
        return CpuGraphStatus::OutOfMemory;
    }
    for (usize index = 0; index < KERNEL_COUNT; ++index)
    {
        const CpuGraphStatus loaded = libraries[index].Load(STAGES[index], kernels[index]);
        if (loaded != CpuGraphStatus::Success)
        {
            return loaded;
        }
    }
    Bind(kernels.GetData(), operations.GetData());
    CpuRenderGraph graph;
    const CpuGraphStatus prepared = PrepareTriangle({operations.GetData(), operations.GetSize()}, graph);
    if (prepared != CpuGraphStatus::Success)
    {
        return prepared;
    }
    Array<uint8> bytes;
    for (uint32 frame = 1; frame <= FRAME_COUNT; ++frame)
    {
        CpuExecutionReport report;
        const CpuGraphStatus executed = graph.Execute({ .ShouldReset = frame == RESET_AT }, report);
        if (executed != CpuGraphStatus::Success)
        {
            return executed;
        }
        for (uint32 index = 0; index < OPERATION_COUNT; ++index)
        {
            if (operations[index].ComputeOrNull != nullptr)
            {
                RenderGraphRayFailures failures;
                const CpuGraphStatus status = graph.ReadFailures(index, failures);
                if (status != CpuGraphStatus::Success)
                {
                    return status;
                }
                if (failures.TotalPixels != 0)
                {
                    std::fputs("Scene shader reported failed pixels. Inspect ReadFailures for the selected scene.\n",
                               stderr);
                    return CpuGraphStatus::AccessViolation;
                }
            }
        }
        if (placement.FinishExports(graph, {}) == false)
        {
            std::fputs("Export failed. Check the selected device or move the export to cpu.\n", stderr);
            return CpuGraphStatus::InvalidArgument;
        }
        for (const Output& output : OUTPUTS)
        {
            if (bytes.TryResize(output.Bytes) == false)
            {
                return CpuGraphStatus::OutOfMemory;
            }
            const CpuGraphStatus copied = placement.ReadOutput(graph, output.Index, {bytes.GetData(), bytes.GetSize()});
            if (copied != CpuGraphStatus::Success)
            {
                return copied;
            }
            std::FILE* fileOrNull = std::fopen(output.File, "ab");
            if (fileOrNull == nullptr)
            {
                return CpuGraphStatus::InvalidArgument;
            }
            const usize written = std::fwrite(bytes.GetData(), 1, bytes.GetSize(), fileOrNull);
            if (std::fclose(fileOrNull) != 0 || written != bytes.GetSize())
            {
                return CpuGraphStatus::InvalidArgument;
            }
        }
    }
    return CpuGraphStatus::Success;
}
} // namespace

// Any argument stops the run after placement is validated. As a compile-time constant this made the rest of Capture
// unreachable, which MSVC reports as an error under /WX.
int main(int argumentCount, char**)
{
    return static_cast<int>(Capture(argumentCount > 1));
}
