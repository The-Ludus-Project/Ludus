#pragma once

// Runs an unchanged render graph on the CPU through CpuRenderGraph, from a capture that build_cpu_graph_captures.py
// wrote: the compiled programs, and one JSON frame per view size with the resources and passes that the CLI's planner
// selected. Test-only.

#include "compiled_kernel.hpp"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/hash/sha256.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/threading/jobs.hpp>

#include <ludus/graphics/renderer/cpu_graph.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <string_view>

namespace ludus::graphics::renderer::testing
{
/// Pixels of the view that sizes a capture's images.
struct CaptureView final
{
    foundation::uint32 Width = 96;
    foundation::uint32 Height = 64;
};

/// Value of an enumeration that the capture spells as its enumerator.
template <typename Value>
struct CaptureName final
{
    std::string_view Name;
    Value Meaning;
};

template <typename Value, foundation::usize Count>
[[nodiscard]] Value FindCaptureName(foundation::parsing::JsonValue value, const CaptureName<Value> (&names)[Count])
{
    std::string_view text;
    REQUIRE(value.String(text) == true);
    CAPTURE(text);
    for (const CaptureName<Value>& candidate : names)
    {
        if (candidate.Name == text)
        {
            return candidate.Meaning;
        }
    }
    FAIL("The capture names a value that this reader does not know");
    return names[0].Meaning;
}

/// Digest of raw outputs, which shows whether two hosts wrote the same bytes.
class OutputDigest final
{
public:
    template <typename Element>
    void Add(const foundation::Array<Element>& elements)
    {
        REQUIRE(mHasher.Add({reinterpret_cast<const foundation::uint8*>(elements.GetData()),
                             elements.GetSize() * sizeof(Element)}) == true);
    }

    /// Print the start of the digest, which is enough to compare two logs.
    void Report(const char* name) const
    {
        constexpr foundation::usize PRINTED_BYTES = 8;
        constexpr char HEXADECIMAL_DIGITS[] = "0123456789abcdef";
        const foundation::Sha256Digest digest = mHasher.Finish();
        char text[PRINTED_BYTES * 2 + 1]{};
        for (foundation::usize index = 0; index < PRINTED_BYTES; ++index)
        {
            text[index * 2] = HEXADECIMAL_DIGITS[digest.Bytes[index] >> 4];
            text[index * 2 + 1] = HEXADECIMAL_DIGITS[digest.Bytes[index] & 0xF];
        }
        WARN("cpu_digest " << name << "=" << text);
    }

private:
    foundation::Sha256Hasher mHasher;
};

/// Whether two outputs hold the same bytes, also where a floating-point comparison would treat them differently.
template <typename Element>
[[nodiscard]] bool HasSameBytes(const foundation::Array<Element>& first, const foundation::Array<Element>& second)
{
    const foundation::usize bytes = first.GetSize() * sizeof(Element);
    return first.GetSize() == second.GetSize() &&
           foundation::ComputeSha256({reinterpret_cast<const foundation::uint8*>(first.GetData()), bytes}) ==
               foundation::ComputeSha256({reinterpret_cast<const foundation::uint8*>(second.GetData()), bytes});
}

/// Larger of a running maximum and one more error. A NaN or infinite error returns infinity, which no tolerance
/// accepts. math::Max would keep the old maximum for a NaN.
[[nodiscard]] constexpr foundation::float64 GetLargerError(foundation::float64 maximum, foundation::float64 error)
{
    return foundation::math::IsFinite(error) == true ? foundation::math::Max(maximum, error)
                                                     : std::numeric_limits<foundation::float64>::infinity();
}

/// One selected graph: its compiled programs, resources and passes. Prepare it with a scene, then execute frames.
class CpuGraphCapture final
{
public:
    /// Load <LUDUS_CPU_KERNEL_DIRECTORY>/<name> for a view that the capture was planned for.
    explicit CpuGraphCapture(const char* name, const CaptureView& view = {})
    {
        const char* directoryOrNull = std::getenv("LUDUS_CPU_KERNEL_DIRECTORY");
        REQUIRE(directoryOrNull != nullptr);
        char path[1024] = {};
        REQUIRE(std::snprintf(path, sizeof(path), "%s/%s/%ux%u.json", directoryOrNull, name, view.Width, view.Height) <
                static_cast<int>(sizeof(path)));
        std::FILE* fileOrNull = std::fopen(path, "rb");
        CAPTURE(path);
        REQUIRE(fileOrNull != nullptr);
        REQUIRE(mText.TryResize(MAX_FRAME_BYTES) == true);
        const foundation::usize bytes = std::fread(mText.GetData(), 1, mText.GetSize(), fileOrNull);
        REQUIRE(std::fclose(fileOrNull) == 0);
        REQUIRE(bytes < MAX_FRAME_BYTES);
        foundation::parsing::ParseError error;
        REQUIRE(mDocument.Read({mText.GetData(), bytes}, error) == foundation::parsing::ParseStatus::Ok);
        const foundation::parsing::JsonValue frame = mDocument.Root();
        loadPrograms(name, frame.Get("programs"));
        readResources(frame.Get("resources"));
        readOperations(frame.Get("operations"));
    }
    CpuGraphCapture(const CpuGraphCapture&) = delete;
    CpuGraphCapture& operator=(const CpuGraphCapture&) = delete;

    /// Freeze a scene and camera. The previous scene's history is discarded.
    void Prepare(const RenderGraphSceneDescription& scene, const ViewDescription& camera)
    {
        REQUIRE(mGraph.Prepare(scene,
                               camera,
                               {mResources.GetData(), mResources.GetSize()},
                               {mOperations.GetData(), mOperations.GetSize()}) ==
                render_graph_cpu::CpuGraphStatus::Success);
    }

    /// Execute one frame and require that no scene pass reported a failed pixel.
    void Execute(foundation::threading::JobSystem* jobSystemOrNull = nullptr)
    {
        render_graph_cpu::CpuExecutionReport report;
        REQUIRE(mGraph.Execute({ .JobSystemOrNull = jobSystemOrNull }, report) ==
                render_graph_cpu::CpuGraphStatus::Success);
        for (foundation::uint32 operation = 0; operation < mOperations.GetSize(); ++operation)
        {
            if (mOperations[operation].ComputeOrNull != nullptr)
            {
                RenderGraphRayFailures failures;
                REQUIRE(mGraph.ReadFailures(operation, failures) == render_graph_cpu::CpuGraphStatus::Success);
                CAPTURE(operation);
                REQUIRE(failures.TotalPixels == 0);
            }
        }
    }

    /// Index of the resource whose authored name ends with a suffix, for example "/visibility".
    [[nodiscard]] foundation::uint32 FindResource(std::string_view suffix) const
    {
        const foundation::parsing::JsonValue resources = mDocument.Root().Get("resources");
        for (foundation::uint32 index = 0; index < mResources.GetSize(); ++index)
        {
            std::string_view name;
            REQUIRE(resources.At(index).Get("name").String(name) == true);
            if (name.ends_with(suffix) == true)
            {
                return index;
            }
        }
        CAPTURE(suffix);
        FAIL("The capture has no such resource");
        return 0;
    }

    /// Copy a whole committed export or graph Buffer.
    template <typename Element>
    [[nodiscard]] foundation::Array<Element> Read(foundation::uint32 resource) const
    {
        REQUIRE(resource < mResources.GetSize());
        const foundation::usize bytes = getResourceBytes(mResources[resource]);
        REQUIRE(bytes % sizeof(Element) == 0);
        foundation::Array<Element> elements;
        REQUIRE(elements.TryResize(bytes / sizeof(Element)) == true);
        REQUIRE(mGraph.ReadOutput(resource, {reinterpret_cast<foundation::uint8*>(elements.GetData()), bytes}) ==
                render_graph_cpu::CpuGraphStatus::Success);
        return elements;
    }

    /// Copy the raw accumulation words of an image dispatch, by operation index.
    [[nodiscard]] foundation::Array<foundation::math::Vector4> ReadAccumulation(foundation::uint32 operation) const
    {
        REQUIRE(operation < mOperations.GetSize());
        const render_graph_cpu::CpuTextureDescription& texture = mResources[mOperations[operation].Color].Texture;
        foundation::Array<foundation::math::Vector4> words;
        REQUIRE(words.TryResize(foundation::usize{texture.Width} * texture.Height * RENDER_GRAPH_ACCUMULATION_WORDS) ==
                true);
        REQUIRE(mGraph.ReadAccumulation(operation,
                                        {reinterpret_cast<foundation::uint8*>(words.GetData()),
                                         words.GetSize() * sizeof(foundation::math::Vector4)}) ==
                render_graph_cpu::CpuGraphStatus::Success);
        return words;
    }

    [[nodiscard]] LUDUS_INLINE foundation::usize GetOperationCount() const
    {
        return mOperations.GetSize();
    }

private:
    static constexpr foundation::usize MAX_FRAME_BYTES = 65536;

    [[nodiscard]] static foundation::uint32 readIndex(foundation::parsing::JsonValue value)
    {
        foundation::uint64 number = 0;
        REQUIRE(value.Integer(number) == true);
        REQUIRE(number <= ~foundation::uint32{0});
        return static_cast<foundation::uint32>(number);
    }

    [[nodiscard]] static bool readFlag(foundation::parsing::JsonValue value)
    {
        bool isSet = false;
        REQUIRE(value.Boolean(isSet) == true);
        return isSet;
    }

    [[nodiscard]] static foundation::usize getResourceBytes(const CpuGraphResource& resource)
    {
        if (resource.BufferBytes != 0)
        {
            return resource.BufferBytes;
        }
        using content::render_graph_format::CpuTextureFormat;
        foundation::usize texelBytes = 4;
        texelBytes = resource.Texture.Format == CpuTextureFormat::Rgba16Float ? 8 : texelBytes;
        texelBytes = resource.Texture.Format == CpuTextureFormat::Rgba32Float ? 16 : texelBytes;
        return foundation::usize{resource.Texture.Width} * resource.Texture.Height * texelBytes;
    }

    void loadPrograms(const char* name, foundation::parsing::JsonValue programs)
    {
        // Kernels keep the entry name as a borrowed string only while they load.
        constexpr CaptureName<const char*> ENTRIES[] = {{"rgEntry", "rgEntry"}, {"EvaluateStage", "EvaluateStage"}};
        for (foundation::usize index = 0; index < programs.Count(); ++index)
        {
            std::string_view program;
            REQUIRE(programs.At(index).Get("id").String(program) == true);
            char path[256] = {};
            REQUIRE(
                std::snprintf(path, sizeof(path), "%s/%.*s", name, static_cast<int>(program.size()), program.data()) <
                static_cast<int>(sizeof(path)));
            render_graph_cpu::tests::LoadedKernel* kernelOrNull =
                new (std::nothrow) render_graph_cpu::tests::LoadedKernel(
                    {path, FindCaptureName(programs.At(index).Get("entry"), ENTRIES)});
            REQUIRE(kernelOrNull != nullptr);
            REQUIRE(mKernels.TryAdd(foundation::core::UniquePtr<render_graph_cpu::tests::LoadedKernel>{kernelOrNull}) ==
                    true);
        }
    }

    void readResources(foundation::parsing::JsonValue resources)
    {
        using content::render_graph_format::CpuTextureFormat;
        constexpr CaptureName<CpuTextureFormat> FORMATS[] = {{"RGBA8Unorm", CpuTextureFormat::Rgba8Unorm},
                                                             {"RGBA16Float", CpuTextureFormat::Rgba16Float},
                                                             {"RGBA32Float", CpuTextureFormat::Rgba32Float},
                                                             {"Depth32Float", CpuTextureFormat::Depth32Float}};
        for (foundation::usize index = 0; index < resources.Count(); ++index)
        {
            const foundation::parsing::JsonValue described = resources.At(index);
            CpuGraphResource resource;
            if (described.Get("buffer_bytes").Valid() == true)
            {
                resource.BufferBytes = readIndex(described.Get("buffer_bytes"));
            }
            else
            {
                resource.Texture = {FindCaptureName(described.Get("format"), FORMATS),
                                    readIndex(described.Get("width")),
                                    readIndex(described.Get("height"))};
                resource.IsExported = described.Get("exported").Valid();
            }
            REQUIRE(mResources.TryAdd(resource) == true);
        }
    }

    [[nodiscard]] static render_graph_cpu::CpuRasterState readRasterState(foundation::parsing::JsonValue value)
    {
        using namespace render_graph_cpu;
        constexpr CaptureName<CpuCullMode> CULLS[] = {{"None", CpuCullMode::None},
                                                      {"Back", CpuCullMode::Back},
                                                      {"Front", CpuCullMode::Front}};
        constexpr CaptureName<CpuFrontFace> FRONTS[] = {{"CounterClockwise", CpuFrontFace::CounterClockwise},
                                                        {"Clockwise", CpuFrontFace::Clockwise}};
        constexpr CaptureName<CpuDepthCompare> COMPARES[] = {{"Never", CpuDepthCompare::Never},
                                                             {"Less", CpuDepthCompare::Less},
                                                             {"LessEqual", CpuDepthCompare::LessEqual},
                                                             {"Equal", CpuDepthCompare::Equal},
                                                             {"Greater", CpuDepthCompare::Greater},
                                                             {"GreaterEqual", CpuDepthCompare::GreaterEqual},
                                                             {"Always", CpuDepthCompare::Always}};
        constexpr CaptureName<CpuBlendMode> BLENDS[] = {{"Opaque", CpuBlendMode::Opaque},
                                                        {"Premultiplied", CpuBlendMode::Premultiplied}};
        return
        {
            .Cull = FindCaptureName(value.Get("cull"), CULLS),
            .Front = FindCaptureName(value.Get("front"), FRONTS),
            .DepthCompare = FindCaptureName(value.Get("depth_compare"), COMPARES),
            .Blend = FindCaptureName(value.Get("blend"), BLENDS),
            .ShouldWriteDepth = readFlag(value.Get("depth_write")),
        };
    }

    void readOperations(foundation::parsing::JsonValue operations)
    {
        // CpuRenderGraph borrows each name, so a binding refers to this table instead of the document.
        constexpr CaptureName<const char*> SYMBOLS[] = {{"LudusPrivateGraphBuffer0", "LudusPrivateGraphBuffer0"},
                                                        {"LudusPrivateGraphBuffer1", "LudusPrivateGraphBuffer1"},
                                                        {"GraphVisibility", "GraphVisibility"},
                                                        {"GraphVisibilityDepth", "GraphVisibilityDepth"}};
        REQUIRE(mBindings.TryResize(operations.Count()) == true);
        for (foundation::usize index = 0; index < operations.Count(); ++index)
        {
            const foundation::parsing::JsonValue described = operations.At(index);
            CpuGraphOperation operation;
            if (described.Get("color").Valid() == true)
            {
                operation.Color = readIndex(described.Get("color"));
                operation.ShouldLoadColor = readFlag(described.Get("color_load"));
            }
            if (described.Get("depth").Valid() == true)
            {
                operation.Depth = readIndex(described.Get("depth"));
                operation.ShouldLoadDepth = readFlag(described.Get("depth_load"));
            }
            const foundation::parsing::JsonValue stages = described.Get("stages");
            if (stages.Valid() == true)
            {
                operation.VertexOrNull = &mKernels[readIndex(stages.At(0))]->Kernel;
                operation.FragmentOrNull = &mKernels[readIndex(stages.At(1))]->Kernel;
                operation.Raster = readRasterState(described.Get("raster"));
            }
            else
            {
                foundation::float64 exposure = 0;
                REQUIRE(described.Get("exposure").Number(exposure) == true);
                operation.ComputeOrNull = &mKernels[readIndex(described.Get("kernel"))]->Kernel;
                operation.SceneData = readIndex(described.Get("scene_data"));
                operation.Launch.Program = readIndex(described.Get("program"));
                operation.Launch.WorkItemCount = readIndex(described.Get("work_items"));
                operation.Launch.AccumulationSamples = readIndex(described.Get("accumulation_samples"));
                operation.Launch.ToneMappingExposure = static_cast<foundation::float32>(exposure);
                operation.Launch.ShouldUsePbrNeutral = readFlag(described.Get("neutral"));
                const foundation::parsing::JsonValue bindings = described.Get("bindings");
                foundation::Array<CpuGraphBinding>& owned = mBindings[index];
                for (foundation::usize binding = 0; binding < bindings.Count(); ++binding)
                {
                    const foundation::parsing::JsonValue bound = bindings.At(binding);
                    REQUIRE(owned.TryAdd({FindCaptureName(bound.Get("name"), SYMBOLS),
                                          readIndex(bound.Get("resource")),
                                          readFlag(bound.Get("writable"))}) == true);
                }
                operation.Bindings = {owned.GetData(), owned.GetSize()};
            }
            REQUIRE(mOperations.TryAdd(operation) == true);
        }
    }

    foundation::Array<char> mText;
    foundation::parsing::JsonDocument mDocument;
    foundation::Array<foundation::core::UniquePtr<render_graph_cpu::tests::LoadedKernel>> mKernels;
    foundation::Array<CpuGraphResource> mResources;
    foundation::Array<foundation::Array<CpuGraphBinding>> mBindings;
    foundation::Array<CpuGraphOperation> mOperations;
    CpuRenderGraph mGraph;
};
} // namespace ludus::graphics::renderer::testing
