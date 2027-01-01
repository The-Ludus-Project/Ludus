#include <ludus/graphics/renderer/render_graph_activation.hpp>

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/ray.h>

#include "../shaders/renderer_gpu_preview_layout.h"
#include "internal/external_input.h"
#include "internal/gpu_denoiser.h"
#include "internal/scene_participation.h"

#include <cstring>
#include <new>
#include <span>
#include <string_view>

// RG3 staging/activation follows the reload contract in
// docs/architecture/render-graph-authoring.md ("Editor interaction, diagnostics
// and hot reload"). Thanks to Christopher Maughan, "The Design of FX Composer",
// GPU Gems, chapter 30, sections 30.6.2-30.6.4, for separating device-independent
// compilation from device instantiation; Ludus prewarms a complete candidate and
// publishes it between frames instead of applying effects lazily to the device.
namespace ludus::graphics::renderer
{
using namespace foundation;
namespace format = content::render_graph_format;
using Status = rhi::RasterStatus;
namespace
{
constexpr uint32 MAX_ASPECT = static_cast<uint32>(format::Aspect::Buffer);
constexpr uint32 MAX_TECHNIQUE = static_cast<uint32>(format::TECHNIQUE_COUNT - 1);
constexpr uint32 MAX_VISIBILITY = static_cast<uint32>(format::Visibility::Both);
constexpr uint32 MAX_TARGET = static_cast<uint32>(format::ShaderTarget::Dxil);
constexpr uint32 MAX_LOAD = static_cast<uint32>(format::Load::Discard);
constexpr uint32 MAX_STORE = static_cast<uint32>(format::Store::Discard);
static_assert(static_cast<uint32>(format::RayTraversal::NativeQuery) == LUDUS_GRAPH_TRAVERSAL_NATIVE_QUERY &&
                  static_cast<uint32>(format::RayTraversal::TriangleLoop) == LUDUS_GRAPH_TRAVERSAL_TRIANGLE_LOOP &&
                  static_cast<uint32>(format::RayTraversal::Custom) == LUDUS_GRAPH_TRAVERSAL_CUSTOM &&
                  static_cast<uint32>(format::RayTraversal::HardwarePipeline) ==
                      LUDUS_GRAPH_TRAVERSAL_HARDWARE_PIPELINE &&
                  static_cast<uint32>(format::RayTraversal::ComputeBvh) == LUDUS_GRAPH_TRAVERSAL_COMPUTE_BVH,
              "cooked pass traversal codes select the linked kernel's strategy");
static_assert(format::FIRST_SAMPLED_TEXTURE_BINDING == LUDUS_GRAPH_COLOR_INPUT_BINDING);
static_assert(format::GetSampledTextureBinding(format::MAX_SAMPLED_TEXTURES - 1) < rhi::RASTER_COMPUTE_BINDING_COUNT);
constexpr uint32 FIRST_ENTRY_CHARACTER = 0x21;
constexpr uint32 LAST_ENTRY_CHARACTER = 0x7E;
bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}
/// Bounded little-endian cursor; any short read latches failure.
class ByteReader final
{
public:
    explicit ByteReader(std::span<const uint8> bytes) noexcept : mBytes(bytes) {}
    [[nodiscard]] uint32 ReadWord() noexcept
    {
        uint32 value = 0;
        if (mIsOk == false || mBytes.size() - mOffset < sizeof(uint32) ||
            TryReadLittleEndian(ludus::foundation::MakeBorrowedView(mBytes.subspan(mOffset, sizeof(uint32))), value) ==
                false)
        {
            mIsOk = false;
            return 0;
        }
        mOffset += sizeof(uint32);
        return value;
    }
    /// Read count bytes followed by zero padding to a four-byte boundary.
    [[nodiscard]] std::span<const uint8> ReadPadded(usize count) noexcept
    {
        const usize padding = (sizeof(uint32) - count % sizeof(uint32)) % sizeof(uint32);
        if (mIsOk == false || mBytes.size() - mOffset < count || mBytes.size() - mOffset - count < padding)
        {
            mIsOk = false;
            return {};
        }
        const std::span<const uint8> result = mBytes.subspan(mOffset, count);
        for (usize i = 0; i < padding; ++i)
        {
            mIsOk = mIsOk == true && mBytes[mOffset + count + i] == 0;
        }
        mOffset += count + padding;
        return result;
    }
    [[nodiscard]] std::span<const uint8> ReadIdentity() noexcept
    {
        if (mIsOk == false || mBytes.size() - mOffset < format::IDENTITY_BYTES)
        {
            mIsOk = false;
            return {};
        }
        const std::span<const uint8> result = mBytes.subspan(mOffset, format::IDENTITY_BYTES);
        mOffset += format::IDENTITY_BYTES;
        return result;
    }
    [[nodiscard]] bool IsOk() const noexcept
    {
        return mIsOk;
    }
    [[nodiscard]] bool IsComplete() const noexcept
    {
        return mIsOk == true && mOffset == mBytes.size();
    }

private:
    std::span<const uint8> mBytes;
    usize mOffset = 0;
    bool mIsOk = true;
};
/// GLSL ES identifier: a letter or underscore, then letters, digits or underscores.
bool IsBlockName(std::span<const uint8> name) noexcept
{
    bool isValid = name.empty() == false && name.size() <= format::MAX_ENTRY_BYTES &&
                   ((name[0] >= 'A' && name[0] <= 'Z') || (name[0] >= 'a' && name[0] <= 'z') || name[0] == '_');
    for (const uint8 character : name)
    {
        isValid =
            isValid == true && ((character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z') ||
                                (character >= '0' && character <= '9') || character == '_');
    }
    return isValid;
}
bool IsEntryName(std::span<const uint8> entry) noexcept
{
    bool isValid = entry.empty() == false && entry.size() <= format::MAX_ENTRY_BYTES;
    for (const uint8 character : entry)
    {
        isValid = isValid == true && character >= FIRST_ENTRY_CHARACTER && character <= LAST_ENTRY_CHARACTER;
    }
    return isValid;
}
} // namespace

struct RenderGraphPackage::State final
{
    /// One decoded artifact; text views borrow Bytes, SPIR-V words are copied aligned.
    struct StageView final
    {
        bool IsPresent = false;
        uint32 InputCount = 0;
        StaticArray<uint32, format::RAY_WORKGROUP_DIMENSIONS> WorkgroupSize{};
        std::string_view Entry;
        std::string_view Text;
        Array<uint32> Words;
        /// DXIL container bytes, borrowed from the package like Text.
        std::span<const uint8> Binary;
        /// Offline Metal library of Text, borrowed from the UseMetalLibraries caller.
        BorrowedView<const uint8> MetalLibrary;
        /// GLSL ES uniform block names by binding number; empty for other targets.
        StaticArray<std::string_view, rhi::RASTER_BINDING_COUNT> Blocks{};
        StaticArray<std::string_view, rhi::RASTER_BINDING_COUNT> TextureNames{};
        StaticArray<uint32, rhi::RASTER_BINDING_COUNT> TextureSamplers{};
    };
    Array<uint8> Bytes;
    format::Header Header{};
    StaticArray<uint32, format::MAX_RAY_PROGRAMS> CaptureWarmupSamples{};
    Array<RenderGraphRecipeKey> RecipeKeys;
    StaticArray<format::Resource, format::MAX_RESOURCES> Resources{};
    StaticArray<format::Camera, format::MAX_CAMERAS> Cameras{};
    StaticArray<format::Pass, format::MAX_PASSES> Passes{};
    StaticArray<BorrowedView<const char>, format::MAX_PASSES> PassNames{};
    bool HasPassNames = false;
    bool HasProgramNames = false;
    StaticArray<BorrowedView<const char>, format::STAGE_ROLE_COUNT> ProgramNames{};
    bool HasLightTransformer = false;
    /// Decoded by DecodeRayPathCapture: the ray kernel is the diagnostic capture variant.
    bool IsRayPathCapture = false;
    /// Decoded by DecodeCaptureProfile: the ray kernels carry the capture shadow-query budget.
    bool IsCaptureProfile = false;
    StaticArray<format::StorageBuffer, format::MAX_STORAGE_BUFFERS> StorageBuffers{};
    usize StorageBufferCount = 0;
    bool HasRelativeSizes = false;
    bool HasPixelBuffers = false;
    bool HasSceneData = false;
    bool HasNativeRay = false;
    bool HasExplicitRayWorkgroup = false;
    bool HasExplicitNativeRayWorkgroup = false;
    bool HasExplicitRayTraversal = false;
    bool HasCustomRayTraversal = false;
    bool HasNativeRayPipeline = false;
    bool HasComputeBvhTraversal = false;
    bool HasNativeRayQueries = false;
    bool HasIndependentPrograms = false;
    bool HasVisibilityFields = false;
    bool CanHaveSceneColorInput = false;
    uint32 SampledTextureCount = 0;
    bool HasExplicitImageLaunchFields = false;
    bool CanHaveSceneStorageTexture = false;
    bool HasIndependentColorAccess = false;
    bool HasSceneStorageTexture = false;
    uint32 ShaderTextureCount = 0;
    bool HasPersistentBuffers = false;
    uint32 NativeRecordStride = 0;
    uint32 RecordReaderMask = 0;
    bool CanHaveRecordReadCompute = false;
    /// Version 50 bits indexed by Pass::RayProgram whose passes dispatch their own per-program kernel.
    uint32 ProgramComputeMask = 0;
    bool CanHaveProgramCompute = false;
    bool HasForwardStages = false;
    bool CanHaveForwardSurfaceCharts = false;
    bool CanHaveDeferredProbeGBuffer = false;
    bool CanHaveDeferredSurfaceChartGBuffer = false;
    bool HasAtmosphereLighting = false;
    bool CanHaveClusteredForward = false;
    bool CanHaveDirectionalNearCascades = false;
    bool CanRefinePointShadowFaces = false;
    bool CanSampleTerrainLayers = false;
    bool CanHaveClusteredDeferred = false;
    bool HasExplicitAccumulation = false;
    bool HasExplicitToneMapping = false;
    bool HasBilinearUpscale = false;
    bool HasMetalFxSpatialUpscale = false;
    bool HasDenoising = false;
    /// Version 29 and later carry each pass's display curve and admit raster ToneMap.
    bool HasToneMappingCurve = false;
    /// Version 31 and later clustered deferred packages carry the opaque G-buffer fragment with every deferred target.
    bool HasOpaqueGBuffer = false;
    /// The version 25 scene resource word names the LTC table: AppendLtcTableBindings adds its slot.
    bool HasLtcTable = false;
    /// The scene resource word names the failure summary: AppendSceneResourceBindings adds its slot after the LTC
    /// table.
    bool HasFailureSummary = false;
    /// Version 58 external input rows, their names borrowed from Bytes, and the slots the ray kernels bind.
    StaticArray<format::ExternalInput, format::MAX_EXTERNAL_INPUTS> ExternalInputs{};
    StaticArray<BorrowedView<const char>, format::MAX_EXTERNAL_INPUTS> ExternalInputNames{};
    uint32 ExternalInputCount = 0;
    uint32 KernelExternalInputCount = 0;
    /// Version 37 World-feature bits: the linked kernel reads the Atmosphere sky table (its last slot) or the aerial
    /// perspective table (before the LTC table). AppendSceneResourceBindings adds them in slot order.
    bool HasAtmosphereSky = false;
    bool HasAerialPerspective = false;
    bool HasVoxelQueries = false;
    bool HasFieldQueries = false;
    bool HasAnalyticQueries = false;
    bool HasHalfPlaneQueries = false;
    bool HasPlanarMaskQueries = false;
    bool HasContourQueries = false;
    /// Version 28 and later ray kernels dispatch the uniform's tile region.
    bool HasRayTiles = false;
    bool HasSceneWorkItems = false;
    // DecodeUniforms validates and writes every active stage before any binding is published.
    // NOLINTNEXTLINE(bugprone-invalid-enum-default-initialization)
    StaticArray<format::UniformBinding, format::MAX_UNIFORM_BINDINGS> UniformBindings{};
    StaticArray<format::UniformBlock, format::MAX_UNIFORM_BLOCKS> UniformBlocks{};
    StaticArray<format::UniformField, format::MAX_UNIFORM_FIELDS> UniformFields{};
    /// Stage binding requirements derived from the uniform records, one table per role.
    static constexpr usize STAGE_BINDING_CAPACITY =
        LUDUS_GRAPH_VISIBILITY_BINDING_COUNT + format::MAX_STORAGE_BUFFERS + LUDUS_GRAPH_LTC_TABLE_BINDING_COUNT +
        LUDUS_GRAPH_FAILURE_BINDING_COUNT + LUDUS_GRAPH_WORLD_TABLE_BINDING_COUNT + format::MAX_SHADER_TEXTURES +
        format::MAX_SAMPLED_TEXTURES + format::MAX_PASS_EXTERNAL_INPUTS;
    // RasterBinding initializes Visibility to Both, including every nested array element.
    // NOLINTNEXTLINE(bugprone-invalid-enum-default-initialization)
    StaticArray<StaticArray<rhi::RasterBinding, STAGE_BINDING_CAPACITY>, format::STAGE_ROLE_COUNT> Bindings{};
    StaticArray<usize, format::STAGE_ROLE_COUNT> BindingCounts{};
    StaticArray<uint8, format::IDENTITY_BYTES> InterfaceIdentity{};
    StaticArray<uint8, format::IDENTITY_BYTES> GenerationIdentity{};
    StaticArray<uint8, format::IDENTITY_BYTES> VertexInterfaceIdentity{};
    StaticArray<rhi::RasterShaderInput, format::VISIBILITY_INPUT_COUNT> Inputs{};
    StaticArray<StaticArray<StageView, format::SHADER_TARGET_COUNT>, format::STAGE_ROLE_COUNT> Stages{};
    RenderGraphPackageStatus DecodeRecords(ByteReader& inoutReader) noexcept;
    RenderGraphPackageStatus DecodeExternalInputs(ByteReader& inoutReader) noexcept;
    RenderGraphPackageStatus DecodeUniforms(ByteReader& inoutReader) noexcept;
    void DeriveBindings() noexcept;
    [[nodiscard]] RenderGraphPackageStatus AppendSceneResourceBindings() noexcept;
    RenderGraphPackageStatus DecodeStages(ByteReader& inoutReader, uint32 stageCount) noexcept;
    RenderGraphPackageStatus DecodeRecipeKeys(ByteReader& inoutReader) noexcept;
    [[nodiscard]] RenderGraphPackageStatus ValidateProgramComputes() const noexcept;
};
RenderGraphPackageStatus RenderGraphPackage::State::DecodeRecipeKeys(ByteReader& inoutReader) noexcept
{
    const uint32 count = inoutReader.ReadWord();
    if (inoutReader.IsOk() == false || count > format::MAX_RECIPE_KEYS)
    {
        return RenderGraphPackageStatus::Malformed;
    }
    if (RecipeKeys.TryResize(count) == false)
    {
        return RenderGraphPackageStatus::OutOfMemory;
    }
    usize previousIndex = 0;
    for (usize i = 0; i < count; ++i)
    {
        const uint32 technique = inoutReader.ReadWord();
        const uint32 target = inoutReader.ReadWord();
        const std::span<const uint8> digest = inoutReader.ReadIdentity();
        if (inoutReader.IsOk() == false || technique > MAX_TECHNIQUE || target > MAX_TARGET)
        {
            return RenderGraphPackageStatus::Malformed;
        }
        const usize index = technique * format::SHADER_TARGET_COUNT + target;
        if (i != 0 && index <= previousIndex)
        {
            return RenderGraphPackageStatus::Malformed;
        }
        previousIndex = index;
        RenderGraphRecipeKey& recipe = RecipeKeys[i];
        recipe.Technique = static_cast<format::Technique>(technique);
        recipe.Target = static_cast<format::ShaderTarget>(target);
        for (usize byte = 0; byte < format::IDENTITY_BYTES; ++byte)
        {
            recipe.Key[byte] = digest[byte];
        }
    }
    return RenderGraphPackageStatus::Ready;
}

RenderGraphPackageStatus RenderGraphPackage::State::ValidateProgramComputes() const noexcept
{
    // Each bit identifies a dispatched program that replaces its writer or reader kernel on every target.
    // Native ray stages keep their merged kernel.
    constexpr uint32 MAX_PROGRAM_COMPUTE_MASK = (uint32{1} << format::MAX_RAY_PROGRAMS) - 1;
    if (ProgramComputeMask > MAX_PROGRAM_COMPUTE_MASK)
    {
        return RenderGraphPackageStatus::Malformed;
    }
    for (const StageView& view : Stages[format::NATIVE_RAY_STAGE_ROLE])
    {
        if (view.IsPresent == true && ProgramComputeMask != 0)
        {
            return RenderGraphPackageStatus::Malformed;
        }
    }
    uint32 dispatchedMask = 0;
    for (usize index = 0; index < Header.PassCount; ++index)
    {
        const format::Pass& pass = Passes[index];
        if (pass.Program == format::Technique::RayTracing && pass.RayProgram < format::MAX_RAY_PROGRAMS)
        {
            dispatchedMask |= uint32{1} << pass.RayProgram;
        }
    }
    if ((ProgramComputeMask & dispatchedMask) != ProgramComputeMask)
    {
        return RenderGraphPackageStatus::Malformed;
    }
    for (usize program = 0; program < format::MAX_RAY_PROGRAMS; ++program)
    {
        const bool hasKernel = ((ProgramComputeMask >> program) & 1U) != 0;
        const bool isReader = ((RecordReaderMask >> program) & 1U) != 0;
        const usize baseRole = isReader == true ? format::RECORD_READ_COMPUTE_STAGE_ROLE
                                                : static_cast<usize>(format::StageRole::PersistentRayCompute);
        bool hasArtifact = false;
        for (usize target = 0; target < format::SHADER_TARGET_COUNT; ++target)
        {
            const StageView& kernel = Stages[format::RAY_PROGRAM_COMPUTE_STAGE_ROLE_FIRST + program][target];
            const StageView& base = Stages[baseRole][target];
            if (kernel.IsPresent != (hasKernel == true && base.IsPresent == true) ||
                (kernel.IsPresent == true && kernel.WorkgroupSize != base.WorkgroupSize))
            {
                return RenderGraphPackageStatus::Malformed;
            }
            hasArtifact = hasArtifact == true || kernel.IsPresent == true;
        }
        if (hasKernel != hasArtifact)
        {
            return RenderGraphPackageStatus::Malformed;
        }
    }
    return RenderGraphPackageStatus::Ready;
}

RenderGraphPackageStatus RenderGraphPackage::State::DecodeStages(ByteReader& inoutReader, uint32 stageCount) noexcept
{
    for (uint32 stage = 0; stage < stageCount; ++stage)
    {
        const uint32 role = inoutReader.ReadWord();
        if (HasNativeRay == false && role >= static_cast<uint32>(format::StageRole::RayCompute))
        {
            return RenderGraphPackageStatus::UnsupportedVersion;
        }
        const uint32 target = inoutReader.ReadWord();
        const uint32 inputCount = inoutReader.ReadWord();
        const uint32 entryBytes = inoutReader.ReadWord();
        const uint32 artifactBytes = inoutReader.ReadWord();
        const uint32 blockCount = inoutReader.ReadWord();
        if (inoutReader.IsOk() == false || role >= format::STAGE_ROLE_COUNT ||
            (HasIndependentPrograms == false && role >= format::LEGACY_STAGE_ROLE_COUNT) ||
            (role == static_cast<uint32>(format::StageRole::PersistentRayCompute) && HasPersistentBuffers == false) ||
            target >= format::SHADER_TARGET_COUNT || blockCount > format::UNIFORM_SLOT_COUNT ||
            (blockCount != 0 && target != static_cast<uint32>(format::ShaderTarget::GlslEs)))
        {
            return RenderGraphPackageStatus::Malformed;
        }
        if (HasProgramNames == true)
        {
            const uint32 length = inoutReader.ReadWord();
            if (length == 0 || length >= rhi::GPU_SCOPE_NAME_BYTES)
            {
                return RenderGraphPackageStatus::Malformed;
            }
            const std::span<const uint8> name = inoutReader.ReadPadded(length);
            const BorrowedView<const char> programName{reinterpret_cast<const char*>(name.data()), name.size()};
            rhi::GpuDebugName validated;
            const BorrowedView<const char> existing = ProgramNames[role];
            if (inoutReader.IsOk() == false || rhi::MakeGpuDebugName(programName, validated) == false ||
                (existing.IsEmpty() == false &&
                 std::string_view{existing.GetDataOrNull(), existing.GetSize()} !=
                     std::string_view{programName.GetDataOrNull(), programName.GetSize()}))
            {
                return RenderGraphPackageStatus::Malformed;
            }
            ProgramNames[role] = programName;
        }
        const bool isNativeRayRole = role == format::NATIVE_RAY_STAGE_ROLE;
        if (isNativeRayRole == true &&
            (HasNativeRayPipeline == false || target != static_cast<uint32>(format::ShaderTarget::Metal)))
        {
            return RenderGraphPackageStatus::Malformed;
        }
        const bool isRecordReader = role == format::RECORD_READ_COMPUTE_STAGE_ROLE;
        if (isRecordReader == true && CanHaveRecordReadCompute == false)
        {
            return RenderGraphPackageStatus::Malformed;
        }
        const bool isProgramCompute =
            role >= format::RAY_PROGRAM_COMPUTE_STAGE_ROLE_FIRST && role < format::ATMOSPHERE_LIGHTING_STAGE_ROLE;
        if (isProgramCompute == true && CanHaveProgramCompute == false)
        {
            return RenderGraphPackageStatus::Malformed;
        }
        const bool isDeferredRole =
            (role >= format::DEFERRED_STAGE_ROLE_FIRST && role <= format::DEFERRED_OPAQUE_GBUFFER_STAGE_ROLE) ||
            role == format::ATMOSPHERE_LIGHTING_STAGE_ROLE;
        const bool isSpecializedForward =
            role >= format::FORWARD_SURFACE_CHART_STAGE_ROLE && role <= format::FORWARD_REALTIME_STAGE_ROLE;
        if (isSpecializedForward == true && CanHaveForwardSurfaceCharts == false)
        {
            return RenderGraphPackageStatus::UnsupportedVersion;
        }
        const bool isDeferredProbe = role == format::DEFERRED_PROBE_GBUFFER_STAGE_ROLE;
        if (isDeferredProbe == true && CanHaveDeferredProbeGBuffer == false)
        {
            return RenderGraphPackageStatus::UnsupportedVersion;
        }
        const bool isDeferredSurfaceChart = role == format::DEFERRED_SURFACE_CHART_GBUFFER_STAGE_ROLE;
        if (isDeferredSurfaceChart == true && CanHaveDeferredSurfaceChartGBuffer == false)
        {
            return RenderGraphPackageStatus::UnsupportedVersion;
        }
        if (isDeferredRole == true && CanHaveClusteredDeferred == false)
        {
            return RenderGraphPackageStatus::UnsupportedVersion;
        }
        if (role == format::DEFERRED_OPAQUE_GBUFFER_STAGE_ROLE && HasOpaqueGBuffer == false)
        {
            return RenderGraphPackageStatus::UnsupportedVersion;
        }
        const bool isClusteredFragment = role == format::CLUSTERED_FORWARD_FRAGMENT_ROLE;
        const bool isForwardDepth = role == format::FORWARD_DEPTH_STAGE_ROLE;
        if ((isClusteredFragment == true || isForwardDepth == true) && CanHaveClusteredForward == false)
        {
            return RenderGraphPackageStatus::UnsupportedVersion;
        }
        const bool isForwardRole = (role >= format::FORWARD_STAGE_ROLE_FIRST && role < format::NATIVE_RAY_STAGE_ROLE) ||
                                   isClusteredFragment == true || isForwardDepth == true || isDeferredRole == true ||
                                   isSpecializedForward == true || isDeferredProbe == true ||
                                   isDeferredSurfaceChart == true;
        if (isForwardRole == true && HasForwardStages == false)
        {
            return RenderGraphPackageStatus::UnsupportedVersion;
        }
        const bool isRayRole =
            (role >= static_cast<uint32>(format::StageRole::RayCompute) && role < format::LEGACY_STAGE_ROLE_COUNT) ||
            role == static_cast<uint32>(format::StageRole::PersistentRayCompute) ||
            role == format::NATIVE_RAY_STAGE_ROLE || role == format::RECORD_READ_COMPUTE_STAGE_ROLE ||
            isProgramCompute == true;
        const bool isVertex = isForwardRole == true
                                  ? (role == static_cast<uint32>(format::StageRole::ForwardVertex) ||
                                     role == static_cast<uint32>(format::StageRole::LightingVertex) ||
                                     role == static_cast<uint32>(format::StageRole::DeferredLightingVertex))
                              : isRayRole == true ? role == static_cast<uint32>(format::StageRole::RayImageVertex)
                                                  : role % format::TECHNIQUE_STAGE_COUNT == 0;
        if (HasVisibilityFields == false && isVertex == true && isRayRole == true && inputCount == 2)
        {
            return RenderGraphPackageStatus::UnsupportedVersion;
        }
        if ((isVertex == false && inputCount != 0) || (isVertex == true && isRayRole == true && inputCount != 1) ||
            (isForwardRole == true &&
             inputCount != (role == static_cast<uint32>(format::StageRole::ForwardVertex) ? format::FORWARD_INPUT_COUNT
                            : (role == static_cast<uint32>(format::StageRole::LightingVertex) ||
                               role == static_cast<uint32>(format::StageRole::DeferredLightingVertex))
                                ? 1
                                : 0)) ||
            (isVertex == true && isRayRole == false && isForwardRole == false &&
             inputCount != format::STATIC_INPUT_COUNT &&
             (HasVisibilityFields == false || inputCount != format::VISIBILITY_INPUT_COUNT)))
        {
            return RenderGraphPackageStatus::Malformed;
        }
        const bool isCompute = role == static_cast<uint32>(format::StageRole::RayCompute) ||
                               role == static_cast<uint32>(format::StageRole::SceneRayCompute) ||
                               role == static_cast<uint32>(format::StageRole::PersistentRayCompute) ||
                               role == format::RECORD_READ_COMPUTE_STAGE_ROLE || isProgramCompute == true ||
                               (role == format::NATIVE_RAY_STAGE_ROLE && HasExplicitNativeRayWorkgroup == true);
        StaticArray<uint32, format::RAY_WORKGROUP_DIMENSIONS> workgroup{};
        if (HasExplicitRayWorkgroup == true && isCompute == true)
        {
            for (uint32& dimension : workgroup)
            {
                dimension = inoutReader.ReadWord();
            }
            if (inoutReader.IsOk() == false || workgroup[0] == 0 || workgroup[1] == 0 || workgroup[2] != 1)
            {
                return RenderGraphPackageStatus::Malformed;
            }
        }
        for (uint32 input = 0; input < inputCount; ++input)
        {
            const uint32 location = inoutReader.ReadWord();
            const uint32 inputFormat = inoutReader.ReadWord();
            const format::InputFormat expected =
                isForwardRole == true ? ((role == static_cast<uint32>(format::StageRole::LightingVertex) ||
                                          role == static_cast<uint32>(format::StageRole::DeferredLightingVertex))
                                             ? format::InputFormat::Float4
                                         : (input == 0 || input == 7)                 ? format::InputFormat::Float3
                                         : (input == 6 || input == 13 || input == 15) ? format::InputFormat::Float2
                                                                                      : format::InputFormat::Float4)
                : input == 0          ? (isRayRole == true ? format::InputFormat::Float2 : format::InputFormat::Float3)
                : input >= format::STATIC_INPUT_COUNT ? format::InputFormat::Float2
                                                      : format::InputFormat::Float4;
            if (location != input || inputFormat != static_cast<uint32>(expected))
            {
                return RenderGraphPackageStatus::Malformed;
            }
        }
        for (const StageView& other : Stages[role])
        {
            if (other.IsPresent == true && (other.InputCount != inputCount || other.WorkgroupSize != workgroup))
            {
                return RenderGraphPackageStatus::Malformed;
            }
        }
        StageView& view = Stages[role][target];
        view.InputCount = inputCount;
        view.WorkgroupSize = workgroup;
        for (uint32 block = 0; block < blockCount; ++block)
        {
            const uint32 slot = inoutReader.ReadWord();
            const uint32 nameBytes = inoutReader.ReadWord();
            if (inoutReader.IsOk() == false ||
                slot >= (isDeferredRole == true ? rhi::RASTER_BINDING_COUNT : format::UNIFORM_SLOT_COUNT) ||
                nameBytes > format::MAX_ENTRY_BYTES || view.Blocks[slot].empty() == false)
            {
                return RenderGraphPackageStatus::Malformed;
            }
            const std::span<const uint8> name = inoutReader.ReadPadded(nameBytes);
            if (inoutReader.IsOk() == false || IsBlockName(name) == false)
            {
                return RenderGraphPackageStatus::Malformed;
            }
            view.Blocks[slot] = {reinterpret_cast<const char*>(name.data()), name.size()};
        }
        if (artifactBytes > format::MAX_ARTIFACT_BYTES)
        {
            return RenderGraphPackageStatus::CapacityExceeded;
        }
        if (isForwardRole == true)
        {
            const uint32 textureCount = inoutReader.ReadWord();
            if (textureCount > rhi::RASTER_BINDING_COUNT ||
                (textureCount != 0 && target != static_cast<uint32>(format::ShaderTarget::GlslEs)))
            {
                return RenderGraphPackageStatus::Malformed;
            }
            for (uint32 texture = 0; texture < textureCount; ++texture)
            {
                const uint32 slot = inoutReader.ReadWord();
                const uint32 sampler = inoutReader.ReadWord();
                const uint32 count = inoutReader.ReadWord();
                if (slot >= rhi::RASTER_BINDING_COUNT ||
                    (sampler >= rhi::RASTER_BINDING_COUNT && sampler != format::ABSENT) ||
                    count > format::MAX_ENTRY_BYTES || view.TextureNames[slot].empty() == false)
                {
                    return RenderGraphPackageStatus::Malformed;
                }
                const std::span<const uint8> name = inoutReader.ReadPadded(count);
                if (inoutReader.IsOk() == false || IsBlockName(name) == false)
                {
                    return RenderGraphPackageStatus::Malformed;
                }
                view.TextureNames[slot] = {reinterpret_cast<const char*>(name.data()), name.size()};
                view.TextureSamplers[slot] = sampler;
            }
        }
        const std::span<const uint8> entry = inoutReader.ReadPadded(entryBytes);
        const std::span<const uint8> artifact = inoutReader.ReadPadded(artifactBytes);
        if (inoutReader.IsOk() == false || IsEntryName(entry) == false || artifact.empty() == true ||
            view.IsPresent == true)
        {
            return RenderGraphPackageStatus::Malformed;
        }
        view.IsPresent = true;
        view.Entry = {reinterpret_cast<const char*>(entry.data()), entry.size()};
        if (target == static_cast<uint32>(format::ShaderTarget::Spirv))
        {
            if (artifact.size() % sizeof(uint32) != 0)
            {
                return RenderGraphPackageStatus::Malformed;
            }
            if (view.Words.TryResize(artifact.size() / sizeof(uint32)) == false)
            {
                return RenderGraphPackageStatus::OutOfMemory;
            }
            for (usize word = 0; word < view.Words.GetSize(); ++word)
            {
                static_cast<void>(
                    TryReadLittleEndian(ludus::foundation::MakeBorrowedView(artifact.subspan(word * sizeof(uint32))),
                                        view.Words[word]));
            }
        }
        else if (target == static_cast<uint32>(format::ShaderTarget::Dxil))
        {
            view.Binary = artifact;
        }
        else
        {
            view.Text = {reinterpret_cast<const char*>(artifact.data()), artifact.size()};
        }
    }
    // Each technique needs its vertex and fragment stage for exactly the same targets.
    for (usize technique = 0; technique < format::TECHNIQUE_COUNT; ++technique)
    {
        if (technique == static_cast<usize>(format::Technique::RayTracing) ||
            format::IsImageTechnique(static_cast<format::Technique>(technique)) == true)
        {
            continue;
        }
        const usize vertexRole = format::GetRasterStageRole(static_cast<format::Technique>(technique), 0);
        for (usize target = 0; target < format::SHADER_TARGET_COUNT; ++target)
        {
            if (Stages[vertexRole][target].IsPresent != Stages[vertexRole + 1][target].IsPresent)
            {
                return RenderGraphPackageStatus::Malformed;
            }
        }
    }
    for (usize target = 0; target < format::SHADER_TARGET_COUNT; ++target)
    {
        const bool hasForward = Stages[format::FORWARD_STAGE_ROLE_FIRST][target].IsPresent;
        if (Stages[format::FORWARD_DEPTH_STAGE_ROLE][target].IsPresent !=
            Stages[format::CLUSTERED_FORWARD_FRAGMENT_ROLE][target].IsPresent)
        {
            return RenderGraphPackageStatus::Malformed;
        }
        for (usize role = format::FORWARD_STAGE_ROLE_FIRST; role < format::NATIVE_RAY_STAGE_ROLE; ++role)
        {
            const bool isFragment = role == static_cast<usize>(format::StageRole::ForwardFragment);
            const bool hasClusteredFragment = Stages[format::CLUSTERED_FORWARD_FRAGMENT_ROLE][target].IsPresent;
            const bool hasRealtime = Stages[format::FORWARD_REALTIME_STAGE_ROLE][target].IsPresent;
            if ((isFragment == true &&
                 (hasRealtime == true && (hasClusteredFragment == true || Stages[role][target].IsPresent == true))) ||
                (isFragment == true && hasClusteredFragment == true && Stages[role][target].IsPresent == true) ||
                (isFragment == true
                     ? (Stages[role][target].IsPresent == true || hasClusteredFragment == true || hasRealtime == true)
                     : Stages[role][target].IsPresent) != hasForward)
            {
                return RenderGraphPackageStatus::Malformed;
            }
        }
    }
    bool hasClusteredForward = false;
    bool hasLegacyForward = false;
    bool hasRealtimeForward = false;
    bool hasSurfaceChartForward = false;
    for (usize target = 0; target < format::SHADER_TARGET_COUNT; ++target)
    {
        hasClusteredForward =
            hasClusteredForward == true || Stages[format::CLUSTERED_FORWARD_FRAGMENT_ROLE][target].IsPresent == true;
        hasLegacyForward = hasLegacyForward == true ||
                           Stages[static_cast<usize>(format::StageRole::ForwardFragment)][target].IsPresent == true;
        hasRealtimeForward =
            hasRealtimeForward == true || Stages[format::FORWARD_REALTIME_STAGE_ROLE][target].IsPresent;
        hasSurfaceChartForward =
            hasSurfaceChartForward == true || Stages[format::FORWARD_SURFACE_CHART_STAGE_ROLE][target].IsPresent;
    }
    if ((hasClusteredForward == true && (hasLegacyForward == true || hasRealtimeForward == true)) ||
        (hasLegacyForward == true && hasRealtimeForward == true) ||
        (hasSurfaceChartForward == true && hasRealtimeForward == false))
    {
        return RenderGraphPackageStatus::Malformed;
    }
    bool hasDeferred = false;
    for (usize target = 0; target < format::SHADER_TARGET_COUNT; ++target)
    {
        hasDeferred = hasDeferred == true || Stages[format::DEFERRED_STAGE_ROLE_FIRST][target].IsPresent == true;
    }
    bool hasDeferredProbe = false;
    bool hasDeferredSurfaceChart = false;
    for (usize target = 0; target < format::SHADER_TARGET_COUNT; ++target)
    {
        hasDeferredProbe =
            hasDeferredProbe == true || Stages[format::DEFERRED_PROBE_GBUFFER_STAGE_ROLE][target].IsPresent == true;
        hasDeferredSurfaceChart = hasDeferredSurfaceChart == true ||
                                  Stages[format::DEFERRED_SURFACE_CHART_GBUFFER_STAGE_ROLE][target].IsPresent == true;
    }
    for (usize target = 0; target < format::SHADER_TARGET_COUNT; ++target)
    {
        const bool hasClusteredTarget = Stages[format::CLUSTERED_FORWARD_FRAGMENT_ROLE][target].IsPresent;
        if (Stages[format::ATMOSPHERE_LIGHTING_STAGE_ROLE][target].IsPresent !=
            (HasAtmosphereLighting == true && Stages[format::DEFERRED_STAGE_ROLE_FIRST][target].IsPresent == true))
        {
            return RenderGraphPackageStatus::Malformed;
        }
        // The probe G-buffer accompanies every deferred target of a package that connects Baked Lighting.
        if (Stages[format::DEFERRED_PROBE_GBUFFER_STAGE_ROLE][target].IsPresent !=
            (hasDeferredProbe == true && Stages[format::DEFERRED_STAGE_ROLE_FIRST][target].IsPresent == true))
        {
            return RenderGraphPackageStatus::Malformed;
        }
        // So does the surface-chart G-buffer.
        if (Stages[format::DEFERRED_SURFACE_CHART_GBUFFER_STAGE_ROLE][target].IsPresent !=
            (hasDeferredSurfaceChart == true && Stages[format::DEFERRED_STAGE_ROLE_FIRST][target].IsPresent == true))
        {
            return RenderGraphPackageStatus::Malformed;
        }
        if (Stages[format::FORWARD_SURFACE_CHART_STAGE_ROLE][target].IsPresent !=
            (hasSurfaceChartForward == true && Stages[format::FORWARD_REALTIME_STAGE_ROLE][target].IsPresent == true))
        {
            return RenderGraphPackageStatus::Malformed;
        }
        for (usize role = format::DEFERRED_STAGE_ROLE_FIRST; role <= format::DEFERRED_OPAQUE_GBUFFER_STAGE_ROLE; ++role)
        {
            const bool isRequired = hasDeferred == true && hasClusteredTarget == true &&
                                    (role != format::DEFERRED_OPAQUE_GBUFFER_STAGE_ROLE || HasOpaqueGBuffer == true);
            if (Stages[role][target].IsPresent != isRequired)
            {
                return RenderGraphPackageStatus::Malformed;
            }
        }
    }
    bool hasNativeRayInvocation = false;
    for (usize pass = 0; pass < Header.PassCount; ++pass)
    {
        hasNativeRayInvocation =
            hasNativeRayInvocation == true || Passes[pass].Traversal == format::RayTraversal::HardwarePipeline;
    }
    if (Stages[format::NATIVE_RAY_STAGE_ROLE][static_cast<usize>(format::ShaderTarget::Metal)].IsPresent !=
        hasNativeRayInvocation)
    {
        return RenderGraphPackageStatus::Malformed;
    }
    bool hasLegacyProfile = false;
    bool hasSceneProfile = false;
    for (usize target = 0; target < format::SHADER_TARGET_COUNT; ++target)
    {
        const bool hasLegacyCompute = Stages[static_cast<usize>(format::StageRole::RayCompute)][target].IsPresent;
        const bool hasPersistentCompute =
            Stages[static_cast<usize>(format::StageRole::PersistentRayCompute)][target].IsPresent;
        const bool hasSceneCompute = Stages[static_cast<usize>(format::StageRole::SceneRayCompute)][target].IsPresent ||
                                     hasPersistentCompute == true;
        if (hasPersistentCompute == true &&
            Stages[static_cast<usize>(format::StageRole::SceneRayCompute)][target].IsPresent == true)
        {
            return RenderGraphPackageStatus::Malformed;
        }
        if (hasLegacyCompute == true && hasSceneCompute == true)
        {
            return RenderGraphPackageStatus::Malformed;
        }
        hasLegacyProfile = hasLegacyProfile == true || hasLegacyCompute == true;
        hasSceneProfile = hasSceneProfile == true || hasSceneCompute == true;
        const bool hasCompute = hasLegacyCompute == true || hasSceneCompute == true;
        if (Stages[static_cast<usize>(format::StageRole::RayImageVertex)][target].IsPresent != hasCompute ||
            Stages[static_cast<usize>(format::StageRole::RayImageFragment)][target].IsPresent != hasCompute)
        {
            return RenderGraphPackageStatus::Malformed;
        }
    }
    return hasLegacyProfile == true && hasSceneProfile == true ? RenderGraphPackageStatus::Malformed
                                                               : RenderGraphPackageStatus::Ready;
}
RenderGraphPackageStatus RenderGraphPackage::State::DecodeUniforms(ByteReader& inoutReader) noexcept
{
    for (uint32 i = 0; i < Header.UniformBindingCount; ++i)
    {
        format::UniformBinding& binding = UniformBindings[i];
        const uint32 program = inoutReader.ReadWord();
        binding.Slot = inoutReader.ReadWord();
        const uint32 stages = inoutReader.ReadWord();
        binding.ValueOffset = inoutReader.ReadWord();
        binding.ValueCount = inoutReader.ReadWord();
        if (program > MAX_TECHNIQUE || (HasIndependentPrograms == false && program >= format::LEGACY_TECHNIQUE_COUNT) ||
            program == static_cast<uint32>(format::Technique::RayTracing) ||
            format::IsImageTechnique(static_cast<format::Technique>(program)) == true || stages == 0 ||
            stages > MAX_VISIBILITY || binding.Slot >= format::UNIFORM_SLOT_COUNT)
        {
            return RenderGraphPackageStatus::Malformed;
        }
        binding.Program = static_cast<format::Technique>(program);
        binding.Stages = static_cast<format::Visibility>(stages);
    }
    for (uint32 i = 0; i < Header.UniformBlockCount; ++i)
    {
        format::UniformBlock& block = UniformBlocks[i];
        block.Binding = inoutReader.ReadWord();
        const uint32 target = inoutReader.ReadWord();
        block.Size = inoutReader.ReadWord();
        if (target > MAX_TARGET || block.Binding >= Header.UniformBindingCount ||
            block.Size > format::MAX_UNIFORM_BLOCK_BYTES)
        {
            return RenderGraphPackageStatus::Malformed;
        }
        block.Target = static_cast<format::ShaderTarget>(target);
    }
    for (uint32 i = 0; i < Header.UniformFieldCount; ++i)
    {
        format::UniformField& field = UniformFields[i];
        field.Binding = inoutReader.ReadWord();
        const uint32 target = inoutReader.ReadWord();
        field.ValueOffset = inoutReader.ReadWord();
        field.Components = inoutReader.ReadWord();
        field.ByteOffset = inoutReader.ReadWord();
        if (target > MAX_TARGET || field.Binding >= Header.UniformBindingCount)
        {
            return RenderGraphPackageStatus::Malformed;
        }
        field.Target = static_cast<format::ShaderTarget>(target);
    }
    return inoutReader.IsOk() == true ? RenderGraphPackageStatus::Ready : RenderGraphPackageStatus::Malformed;
}
void RenderGraphPackage::State::DeriveBindings() noexcept
{
    // The same rule as the compiled header: each stage declares its technique's slots,
    // with the largest carried block as the uniform range. RenderGraph rechecks the result.
    for (uint32 i = 0; i < Header.UniformBindingCount; ++i)
    {
        const format::UniformBinding& binding = UniformBindings[i];
        usize bytes = 0;
        for (uint32 block = 0; block < Header.UniformBlockCount; ++block)
        {
            if (UniformBlocks[block].Binding == i && UniformBlocks[block].Size > bytes)
            {
                bytes = UniformBlocks[block].Size;
            }
        }
        for (usize stage = 0; stage < format::TECHNIQUE_STAGE_COUNT; ++stage)
        {
            const bool isVertex = stage == 0;
            const bool isRead = binding.Stages == format::Visibility::Both ||
                                (isVertex == true && binding.Stages == format::Visibility::Vertex) ||
                                (isVertex == false && binding.Stages == format::Visibility::Fragment);
            const usize role = format::GetRasterStageRole(binding.Program, stage);
            if (isRead == false || BindingCounts[role] == format::UNIFORM_SLOT_COUNT)
            {
                continue;
            }
            rhi::RasterBinding& entry = Bindings[role][BindingCounts[role]++];
            entry.Binding = binding.Slot;
            entry.Kind = rhi::RasterBindingKind::UniformBuffer;
            entry.Visibility = isVertex == true ? rhi::RasterVisibility::Vertex : rhi::RasterVisibility::Fragment;
            entry.MinSize = bytes;
        }
    }
}
RenderGraphPackageStatus RenderGraphPackage::State::AppendSceneResourceBindings() noexcept
{
    // Reconstruct the reflected compute bindings in slot order from the scene resource word and pass records.
    bool hasVisibilityBuffer = false;
    for (usize i = 0; i < Header.PassCount; ++i)
    {
        hasVisibilityBuffer = hasVisibilityBuffer == true || Passes[i].Visibility != format::ABSENT;
    }
    const auto hasArtifact = [this](usize role) noexcept {
        bool isPresent = false;
        for (const StageView& view : Stages[role])
        {
            isPresent = isPresent == true || view.IsPresent == true;
        }
        return isPresent;
    };
    const usize persistentRole = static_cast<usize>(format::StageRole::PersistentRayCompute);
    bool hasComputeRole = false;
    // The native Metal ray pipeline's stages are linked from the same kernel, so they count failures too; the LTC
    // table is never bound to them.
    for (const usize role : {static_cast<usize>(format::StageRole::RayCompute),
                             static_cast<usize>(format::StageRole::SceneRayCompute),
                             persistentRole,
                             format::NATIVE_RAY_STAGE_ROLE,
                             format::RECORD_READ_COMPUTE_STAGE_ROLE})
    {
        const bool isNativeStages = role == format::NATIVE_RAY_STAGE_ROLE;
        const bool isRecordReader = role == format::RECORD_READ_COMPUTE_STAGE_ROLE;
        if (hasArtifact(role) == false ||
            (isNativeStages == true && HasFailureSummary == false && NativeRecordStride == 0))
        {
            continue;
        }
        hasComputeRole = true;
        if (BindingCounts[role] == 0)
        {
            // GetPrograms describes the native stages with the persistent layout when the generation has one.
            rhi::RasterShaderDescription description;
            SetRenderGraphRayInterface(description,
                                       rhi::ShaderStage::Compute,
                                       role == persistentRole || isRecordReader == true ||
                                           (isNativeStages == true && hasArtifact(persistentRole)),
                                       hasVisibilityBuffer,
                                       HasNativeRayQueries);
            for (const rhi::RasterBinding& binding : description.Bindings)
            {
                rhi::RasterBinding& entry = Bindings[role][BindingCounts[role]++];
                entry = binding;
                if (NativeRecordStride != 0 && entry.Binding == LUDUS_GRAPH_BUFFER1_BINDING)
                {
                    entry.MinSize = NativeRecordStride;
                    // The DXIL artifacts address a record past the structured element limit as byte-address
                    // storage; the other backends bind the same range and keep their structured records.
                    entry.IsByteAddressed = NativeRecordStride > rhi::MAX_DXIL_STRUCTURED_STRIDE_BYTES;
                    if (isNativeStages == true || isRecordReader == true)
                    {
                        entry.Kind = rhi::RasterBindingKind::StorageRead;
                    }
                }
            }
        }
        // Native ray stages bind neither World-feature table: their kernels never define the slots.
        const bool hasAerialPerspective = HasAerialPerspective == true && isNativeStages == false;
        const bool hasAtmosphereSky = HasAtmosphereSky == true && isNativeStages == false;
        const bool hasReaderCapture = IsRayPathCapture == true && isRecordReader == true;
        const usize appended =
            (hasReaderCapture == true ? 1 : 0) +
            (HasLtcTable == true && isNativeStages == false ? LUDUS_GRAPH_LTC_TABLE_BINDING_COUNT : 0) +
            (HasFailureSummary == true ? LUDUS_GRAPH_FAILURE_BINDING_COUNT : 0) +
            (hasAerialPerspective == true ? 1 : 0) + (hasAtmosphereSky == true ? 1 : 0) + SampledTextureCount +
            (HasSceneStorageTexture == true ? 1 : 0) + ShaderTextureCount + KernelExternalInputCount;
        if (Bindings[role].GetSize() - BindingCounts[role] < appended)
        {
            return RenderGraphPackageStatus::CapacityExceeded;
        }
        for (uint32 slot = 0; slot < ShaderTextureCount; ++slot)
        {
            Bindings[role][BindingCounts[role]++] = {format::FIRST_SHADER_TEXTURE_BINDING + slot,
                                                     rhi::RasterBindingKind::StorageTexture2DReadWrite,
                                                     rhi::RasterVisibility::Compute,
                                                     0};
        }
        if (hasReaderCapture == true)
        {
            Bindings[role][BindingCounts[role]++] = {LUDUS_RAY_PATH_CAPTURE_BINDING,
                                                     rhi::RasterBindingKind::StorageReadWrite,
                                                     rhi::RasterVisibility::Compute,
                                                     LUDUS_RAY_PATH_CAPTURE_WORD_BYTES};
        }
        if (HasSceneStorageTexture == true)
        {
            Bindings[role][BindingCounts[role]++] = {LUDUS_GRAPH_STORAGE_TEXTURE_BINDING,
                                                     rhi::RasterBindingKind::StorageTexture2DReadWrite,
                                                     rhi::RasterVisibility::Compute,
                                                     0};
        }
        if (hasAerialPerspective == true)
        {
            Bindings[role][BindingCounts[role]++] = {LUDUS_GRAPH_AERIAL_PERSPECTIVE_BINDING,
                                                     rhi::RasterBindingKind::StorageRead,
                                                     rhi::RasterVisibility::Compute,
                                                     LUDUS_GPU_PREVIEW_VECTOR_BYTES};
        }
        if (SampledTextureCount != 0)
        {
            Bindings[role][BindingCounts[role]++] = {format::FIRST_SAMPLED_TEXTURE_BINDING,
                                                     rhi::RasterBindingKind::Texture2D,
                                                     rhi::RasterVisibility::Compute,
                                                     0};
        }
        if (HasLtcTable == true && isNativeStages == false)
        {
            Bindings[role][BindingCounts[role]++] = {LUDUS_GRAPH_LTC_TABLE_BINDING,
                                                     rhi::RasterBindingKind::StorageRead,
                                                     rhi::RasterVisibility::Compute,
                                                     LUDUS_GPU_PREVIEW_VECTOR_BYTES};
        }
        if (HasFailureSummary == true)
        {
            Bindings[role][BindingCounts[role]++] = {LUDUS_GRAPH_FAILURE_BINDING,
                                                     rhi::RasterBindingKind::StorageReadWrite,
                                                     rhi::RasterVisibility::Compute,
                                                     sizeof(uint32)};
        }
        if (hasAtmosphereSky == true)
        {
            Bindings[role][BindingCounts[role]++] = {LUDUS_GRAPH_ATMOSPHERE_SKY_BINDING,
                                                     rhi::RasterBindingKind::StorageRead,
                                                     rhi::RasterVisibility::Compute,
                                                     LUDUS_GPU_PREVIEW_VECTOR_BYTES};
        }
        for (uint32 slot = 1; slot < SampledTextureCount; ++slot)
        {
            Bindings[role][BindingCounts[role]++] = {format::GetSampledTextureBinding(slot),
                                                     rhi::RasterBindingKind::Texture2D,
                                                     rhi::RasterVisibility::Compute,
                                                     0};
        }
        for (uint32 slot = 0; slot < KernelExternalInputCount; ++slot)
        {
            Bindings[role][BindingCounts[role]++] = {format::FIRST_EXTERNAL_INPUT_BINDING + slot,
                                                     rhi::RasterBindingKind::StorageRead,
                                                     rhi::RasterVisibility::Compute,
                                                     LUDUS_GPU_PREVIEW_VECTOR_BYTES};
        }
    }
    return hasComputeRole == true ? RenderGraphPackageStatus::Ready : RenderGraphPackageStatus::Malformed;
}
RenderGraphPackageStatus RenderGraphPackage::State::DecodeExternalInputs(ByteReader& inoutReader) noexcept
{
    const uint32 count = inoutReader.ReadWord();
    if (inoutReader.IsOk() == false || (count == 0 && HasAtmosphereLighting == false))
    {
        return RenderGraphPackageStatus::Malformed;
    }
    if (count > format::MAX_EXTERNAL_INPUTS)
    {
        return RenderGraphPackageStatus::CapacityExceeded;
    }
    ExternalInputCount = count;
    for (uint32 index = 0; index < count; ++index)
    {
        format::ExternalInput& input = ExternalInputs[index];
        input.Version = inoutReader.ReadWord();
        input.Stride = inoutReader.ReadWord();
        input.Count = inoutReader.ReadWord();
        input.TargetMask = inoutReader.ReadWord();
        if (inoutReader.IsOk() == false)
        {
            return RenderGraphPackageStatus::Malformed;
        }
        if (input.Version != format::EXTERNAL_INPUT_VERSION)
        {
            return RenderGraphPackageStatus::UnsupportedVersion;
        }
        if (format::IsExternalInputAdmitted(input) == false)
        {
            return RenderGraphPackageStatus::Malformed;
        }
        for (usize target = 0; target < format::SHADER_TARGET_COUNT; ++target)
        {
            if (format::HasExternalInputTarget(input, static_cast<format::ShaderTarget>(target)) == false)
            {
                continue;
            }
            const std::span<const uint8> digest = inoutReader.ReadIdentity();
            for (usize i = 0; i < digest.size(); ++i)
            {
                input.LayoutDigests[target][i] = digest[i];
            }
        }
        const uint32 length = inoutReader.ReadWord();
        if (length == 0 || length > format::MAX_PASS_NAME_BYTES)
        {
            return RenderGraphPackageStatus::Malformed;
        }
        const std::span<const uint8> name = inoutReader.ReadPadded(length);
        ExternalInputNames[index] = {reinterpret_cast<const char*>(name.data()), name.size()};
        rhi::GpuDebugName validated;
        if (inoutReader.IsOk() == false || rhi::MakeGpuDebugName(ExternalInputNames[index], validated) == false)
        {
            return RenderGraphPackageStatus::Malformed;
        }
        for (uint32 earlier = 0; earlier < index; ++earlier)
        {
            const BorrowedView<const char> other = ExternalInputNames[earlier];
            if (std::string_view{other.GetDataOrNull(), other.GetSize()} ==
                std::string_view{ExternalInputNames[index].GetDataOrNull(), ExternalInputNames[index].GetSize()})
            {
                return RenderGraphPackageStatus::Malformed;
            }
        }
    }
    for (uint32 index = 0; index < Header.PassCount; ++index)
    {
        format::Pass& pass = Passes[index];
        for (uint32& input : pass.ExternalInputs)
        {
            input = inoutReader.ReadWord();
        }
        if (inoutReader.IsOk() == false || format::AreExternalInputsAdmitted(pass, count) == false)
        {
            return RenderGraphPackageStatus::Malformed;
        }
        const uint32 slots = format::GetExternalInputCount(pass);
        KernelExternalInputCount = slots > KernelExternalInputCount ? slots : KernelExternalInputCount;
    }
    if (count == 0)
    {
        return RenderGraphPackageStatus::Ready;
    }
    // Only the scene compute kernel with persistent buffers has the slots, and a layout exists for each target it has.
    bool hasKernel = false;
    for (usize target = 0; target < format::SHADER_TARGET_COUNT; ++target)
    {
        if (Stages[static_cast<usize>(format::StageRole::PersistentRayCompute)][target].IsPresent == false)
        {
            continue;
        }
        hasKernel = true;
        for (uint32 index = 0; index < count; ++index)
        {
            if (format::HasExternalInputTarget(ExternalInputs[index], static_cast<format::ShaderTarget>(target)) ==
                false)
            {
                return RenderGraphPackageStatus::Malformed;
            }
        }
    }
    // A nonempty table needs at least one external input reader.
    return hasKernel == false || KernelExternalInputCount == 0 ? RenderGraphPackageStatus::Malformed
                                                               : RenderGraphPackageStatus::Ready;
}
RenderGraphPackageStatus RenderGraphPackage::State::DecodeRecords(ByteReader& inoutReader) noexcept
{
    for (uint32 i = 0; i < Header.ResourceCount; ++i)
    {
        format::Resource& resource = Resources[i];
        resource.Width = inoutReader.ReadWord();
        resource.Height = inoutReader.ReadWord();
        const uint32 aspect = inoutReader.ReadWord();
        resource.Backing = inoutReader.ReadWord();
        resource.IsSurface = inoutReader.ReadWord();
        resource.IsExported = inoutReader.ReadWord();
        if (HasRelativeSizes == true)
        {
            resource.ViewNumerator = inoutReader.ReadWord();
            resource.ViewDenominator = inoutReader.ReadWord();
            if (resource.ViewNumerator > format::MAX_TARGET_EXTENT || resource.ViewDenominator == 0 ||
                resource.ViewDenominator > format::MAX_TARGET_EXTENT)
            {
                return RenderGraphPackageStatus::Malformed;
            }
        }
        if (HasPixelBuffers == true)
        {
            resource.BytesPerPixel = inoutReader.ReadWord();
        }
        if (aspect > MAX_ASPECT || (aspect == MAX_ASPECT && HasPersistentBuffers == false))
        {
            return RenderGraphPackageStatus::Malformed;
        }
        resource.Kind = static_cast<format::Aspect>(aspect);
    }
    for (uint32 i = 0; i < Header.CameraCount; ++i)
    {
        Cameras[i].Target = inoutReader.ReadWord();
    }
    for (uint32 i = 0; i < Header.PassCount; ++i)
    {
        format::Pass& pass = Passes[i];
        const uint32 program = inoutReader.ReadWord();
        pass.Camera = inoutReader.ReadWord();
        pass.Color = inoutReader.ReadWord();
        pass.Depth = inoutReader.ReadWord();
        const uint32 colorLoad = inoutReader.ReadWord();
        const uint32 colorStore = inoutReader.ReadWord();
        const uint32 depthLoad = inoutReader.ReadWord();
        const uint32 depthStore = inoutReader.ReadWord();
        pass.AllowsRepeatedCoverage = inoutReader.ReadWord();
        pass.SceneData =
            HasSceneData == true ? inoutReader.ReadWord() : ::ludus::content::render_graph_format::SCENE_DATA_ALL;
        if (HasPersistentBuffers == true)
        {
            pass.RayProgram = inoutReader.ReadWord();
            pass.Buffer0 = inoutReader.ReadWord();
            pass.Buffer1 = inoutReader.ReadWord();
        }
        pass.Visibility = HasVisibilityFields == true ? inoutReader.ReadWord() : format::ABSENT;
        pass.VisibilityDepth = HasVisibilityFields == true ? inoutReader.ReadWord() : format::ABSENT;
        pass.AccumulationSamples =
            HasExplicitAccumulation == true
                ? inoutReader.ReadWord()
                : (program == static_cast<uint32>(format::Technique::RayTracing) ? format::MAX_ACCUMULATION_SAMPLES
                                                                                 : 0);
        if (HasExplicitToneMapping == true)
        {
            const uint32 exposureBits = inoutReader.ReadWord();
            std::memcpy(&pass.ToneMappingExposure, &exposureBits, sizeof(exposureBits));
        }
        pass.SourceColor = HasBilinearUpscale == true ? inoutReader.ReadWord() : format::ABSENT;
        pass.DenoisingQuality = HasDenoising == true ? inoutReader.ReadWord() : 0;
        const uint32 traversal = HasExplicitRayTraversal == true ? inoutReader.ReadWord() : 0;
        const uint32 maximumTraversal =
            static_cast<uint32>(HasComputeBvhTraversal == true  ? format::RayTraversal::ComputeBvh
                                : HasNativeRayPipeline == true  ? format::RayTraversal::HardwarePipeline
                                : HasCustomRayTraversal == true ? format::RayTraversal::Custom
                                                                : format::RayTraversal::TriangleLoop);
        if (traversal > maximumTraversal ||
            (program != static_cast<uint32>(format::Technique::RayTracing) && traversal != 0))
        {
            return RenderGraphPackageStatus::Malformed;
        }
        pass.Traversal = static_cast<format::RayTraversal>(traversal);
        // Earlier generations imply Reinhard, the zero code.
        const uint32 curve = HasToneMappingCurve == true ? inoutReader.ReadWord() : 0;
        if (curve > static_cast<uint32>(format::DisplayCurve::PbrNeutral))
        {
            return RenderGraphPackageStatus::Malformed;
        }
        pass.ToneMappingCurve = static_cast<format::DisplayCurve>(curve);
        pass.WorkItemCount = HasSceneWorkItems == true ? inoutReader.ReadWord() : 0;
        const uint32 storageFirst = CanHaveSceneStorageTexture == true ? inoutReader.ReadWord() : 0;
        const uint32 storageSecond = CanHaveSceneStorageTexture == true ? inoutReader.ReadWord() : 0;
        pass.ImageLaunchWidth = HasExplicitImageLaunchFields == true ? inoutReader.ReadWord() : 0;
        pass.ImageLaunchHeight = HasExplicitImageLaunchFields == true ? inoutReader.ReadWord() : 0;
        if (HasIndependentColorAccess == true)
        {
            if (storageFirst > 1 || storageSecond != 0)
            {
                return RenderGraphPackageStatus::Malformed;
            }
            pass.HasStorageTexture = storageFirst == 1;
        }
        else if (storageFirst != 0 || storageSecond != 0)
        {
            if (storageFirst == 0 || storageSecond == 0 || pass.ImageLaunchWidth != 0 || pass.ImageLaunchHeight != 0)
            {
                return RenderGraphPackageStatus::Malformed;
            }
            pass.HasStorageTexture = true;
            pass.ImageLaunchWidth = storageFirst;
            pass.ImageLaunchHeight = storageSecond;
        }
        HasSceneStorageTexture = HasSceneStorageTexture == true || pass.HasStorageTexture == true;
        if ((pass.ImageLaunchWidth == 0) != (pass.ImageLaunchHeight == 0) ||
            uint64(pass.ImageLaunchWidth) * pass.ImageLaunchHeight > format::MAX_SCENE_WORK_ITEMS ||
            ((pass.ImageLaunchWidth != 0 || pass.HasStorageTexture == true) &&
             (pass.WorkItemCount != 0 || program != static_cast<uint32>(format::Technique::RayTracing))) ||
            pass.WorkItemCount > format::MAX_SCENE_WORK_ITEMS ||
            (pass.WorkItemCount != 0 && (program != static_cast<uint32>(format::Technique::RayTracing) ||
                                         pass.Camera != format::ABSENT || pass.Color != format::ABSENT)))
        {
            return RenderGraphPackageStatus::Malformed;
        }
        if (pass.HasStorageTexture == true)
        {
            // Keep explicit storage dimensions available to callers of GetPlan.
            pass.StorageLaunchWidth = pass.ImageLaunchWidth;
            pass.StorageLaunchHeight = pass.ImageLaunchHeight;
            pass.ImageLaunchWidth = 0;
            pass.ImageLaunchHeight = 0;
        }
        HasNativeRayQueries =
            HasNativeRayQueries == true || (program == static_cast<uint32>(format::Technique::RayTracing) &&
                                            (pass.Traversal == format::RayTraversal::NativeQuery ||
                                             pass.Traversal == format::RayTraversal::HardwarePipeline));
        const bool isUpscale = format::IsImageTechnique(static_cast<format::Technique>(program)) == true;
        if (program == static_cast<uint32>(format::Technique::RayTracing) && pass.SourceColor != format::ABSENT)
        {
            SampledTextureCount = 1;
        }
        if (pass.DenoisingQuality > static_cast<uint32>(format::ProcessingQuality::High) ||
            (isUpscale == true && (HasBilinearUpscale == false || pass.SceneData != 0)) ||
            (program > static_cast<uint32>(format::Technique::BilinearUpscale) && HasMetalFxSpatialUpscale == false) ||
            (isUpscale == false && pass.SourceColor != format::ABSENT &&
             (CanHaveSceneColorInput == false || program != static_cast<uint32>(format::Technique::RayTracing) ||
              pass.WorkItemCount != 0)) ||
            program > MAX_TECHNIQUE || (HasIndependentPrograms == false && program >= format::LEGACY_TECHNIQUE_COUNT) ||
            colorLoad > MAX_LOAD || depthLoad > MAX_LOAD || colorStore > MAX_STORE || depthStore > MAX_STORE ||
            pass.AccumulationSamples > format::MAX_ACCUMULATION_SAMPLES ||
            (program != static_cast<uint32>(format::Technique::RayTracing) &&
             (pass.AccumulationSamples != 0 || pass.DenoisingQuality != 0 ||
              (HasToneMappingCurve == false && pass.ToneMappingExposure != 0))) ||
            (pass.SceneData & ~::ludus::content::render_graph_format::SCENE_DATA_ALL) != 0 ||
            (isUpscale == false && (pass.SceneData & ::ludus::content::render_graph_format::SCENE_DATA_GEOMETRY) == 0))
        {
            return RenderGraphPackageStatus::Malformed;
        }
        pass.Program = static_cast<format::Technique>(program);
        pass.ColorLoad = static_cast<format::Load>(colorLoad);
        pass.ColorStore = static_cast<format::Store>(colorStore);
        pass.DepthLoad = static_cast<format::Load>(depthLoad);
        pass.DepthStore = static_cast<format::Store>(depthStore);
        if (format::IsToneMappingAdmitted(pass) == false)
        {
            return RenderGraphPackageStatus::Malformed;
        }
    }
    return inoutReader.IsOk() == true ? RenderGraphPackageStatus::Ready : RenderGraphPackageStatus::Malformed;
}

RenderGraphPackage::RenderGraphPackage() noexcept = default;
RenderGraphPackage::~RenderGraphPackage() noexcept = default;
RenderGraphPackageStatus RenderGraphPackage::Decode(BorrowedView<const uint8> bytes) noexcept
{
    return decode(bytes, format::PACKAGE_MAGIC);
}
RenderGraphPackageStatus RenderGraphPackage::DecodeRayPathCapture(BorrowedView<const uint8> bytes) noexcept
{
    return decode(bytes, format::RAY_PATH_CAPTURE_PACKAGE_MAGIC);
}
RenderGraphPackageStatus RenderGraphPackage::DecodeCaptureProfile(BorrowedView<const uint8> bytes) noexcept
{
    return decode(bytes, format::CAPTURE_PROFILE_PACKAGE_MAGIC);
}
RenderGraphPackageStatus RenderGraphPackage::decode(BorrowedView<const uint8> bytes, uint32 expectedMagic) noexcept
{
    if (mState.Get() != nullptr)
    {
        return RenderGraphPackageStatus::InvalidState;
    }
    if (bytes.IsValid() == false || bytes.GetSize() < format::HEADER_BYTES)
    {
        return RenderGraphPackageStatus::Malformed;
    }
    if (bytes.GetSize() > format::MAX_PACKAGE_BYTES)
    {
        return RenderGraphPackageStatus::CapacityExceeded;
    }
    State* allocationOrNull = new (std::nothrow) State;
    core::UniquePtr<State> candidate{allocationOrNull};
    if (candidate.Get() == nullptr || candidate->Bytes.TryResize(bytes.GetSize()) == false)
    {
        return RenderGraphPackageStatus::OutOfMemory;
    }
    // Copy first: every later view borrows owned storage, never the caller's buffer.
    const uint8* source = bytes.GetDataOrNull();
    for (usize i = 0; i < bytes.GetSize(); ++i)
    {
        candidate->Bytes[i] = source[i];
    }
    ByteReader reader{foundation::MakeSpan(candidate->Bytes)};
    const uint32 magic = reader.ReadWord();
    const uint32 version = reader.ReadWord();
    if (magic != expectedMagic ||
        (version != format::ATMOSPHERE_LIGHTING_PACKAGE_VERSION && version != format::EXTERNAL_INPUT_PACKAGE_VERSION &&
         version != format::TERRAIN_LAYER_PACKAGE_VERSION && version != format::SCENE_DOMAIN_PACKAGE_VERSION &&
         version != format::SPATIAL_ANTIALIASING_PACKAGE_VERSION &&
         version != format::POINT_SHADOW_FACE_PACKAGE_VERSION && version != format::DRAW_SELECTION_PACKAGE_VERSION &&
         version != format::COLOR_ENCODING_PACKAGE_VERSION && version != format::PROGRAM_NAME_PACKAGE_VERSION &&
         version != format::PROGRAM_COMPUTE_PACKAGE_VERSION && version != format::NAMED_UNIFORM_PACKAGE_VERSION &&
         version != format::SHADER_TEXTURE_CLEAR_PACKAGE_VERSION &&
         version != format::SAMPLED_TEXTURES_PACKAGE_VERSION &&
         version != format::SHADER_TEXTURE_ACCESS_PACKAGE_VERSION && version != format::RECORD_READER_PACKAGE_VERSION &&
         version != format::NATIVE_GRAPH_RECORD_PACKAGE_VERSION && version != format::IMAGE_LAUNCH_PACKAGE_VERSION &&
         version != format::STORAGE_TEXTURE_PACKAGE_VERSION && version != format::SCENE_COLOR_INPUT_PACKAGE_VERSION &&
         version != format::DIRECTIONAL_NEAR_PACKAGE_VERSION && version != format::SCENE_WORK_ITEMS_PACKAGE_VERSION &&
         version != format::WORLD_FEATURE_PACKAGE_VERSION &&
         version != format::DEFERRED_SURFACE_CHART_GBUFFER_PACKAGE_VERSION &&
         version != format::DEFERRED_PROBE_GBUFFER_PACKAGE_VERSION && version != format::RECIPE_KEY_PACKAGE_VERSION &&
         version != format::FORWARD_SURFACE_CHART_PACKAGE_VERSION &&
         version != format::CAPTURE_WARMUP_PACKAGE_VERSION && version != format::LIGHT_TRANSFORMER_PACKAGE_VERSION &&
         version != format::OPAQUE_GBUFFER_PACKAGE_VERSION &&
         version != format::RASTER_MESH_LIGHT_BOUND_PACKAGE_VERSION &&
         version != format::RASTER_TONE_MAPPING_PACKAGE_VERSION && version != format::TILED_RAY_PACKAGE_VERSION &&
         version != format::RASTER_MESH_LIGHT_POLYGON_PACKAGE_VERSION &&
         version != format::RASTER_MESH_LIGHT_PACKAGE_VERSION && version != format::LTC_TABLE_PACKAGE_VERSION &&
         version != format::CLUSTERED_DEFERRED_PACKAGE_VERSION &&
         version != format::CLUSTERED_FORWARD_PACKAGE_VERSION && version != format::COMPUTE_BVH_PACKAGE_VERSION &&
         version != format::RAY_WORKGROUP_PACKAGE_VERSION && version != format::NATIVE_RAY_PIPELINE_PACKAGE_VERSION &&
         version != format::CUSTOM_RAY_PACKAGE_VERSION && version != format::SOFTWARE_RAY_PACKAGE_VERSION &&
         version != format::METALFX_SPATIAL_PACKAGE_VERSION && version != format::DENOISING_PACKAGE_VERSION &&
         version != format::BILINEAR_PACKAGE_VERSION && version != format::TONE_MAPPING_PACKAGE_VERSION &&
         version != format::ACCUMULATION_PACKAGE_VERSION && version != format::FORWARD_PACKAGE_VERSION &&
         version != format::PIXEL_BUFFER_PACKAGE_VERSION && version != format::VISIBILITY_PACKAGE_VERSION &&
         version != format::ORDERED_PACKAGE_VERSION && version != format::STORAGE_PACKAGE_VERSION &&
         version != format::INDEPENDENT_PROGRAM_PACKAGE_VERSION && version != format::NATIVE_RAY_PACKAGE_VERSION &&
         version != format::SCENE_PACKAGE_VERSION && version != format::VIEW_PACKAGE_VERSION &&
         version != format::NAMED_PACKAGE_VERSION && version != format::LEGACY_PACKAGE_VERSION))
    {
        return RenderGraphPackageStatus::UnsupportedVersion;
    }
    candidate->IsRayPathCapture = expectedMagic == format::RAY_PATH_CAPTURE_PACKAGE_MAGIC;
    candidate->IsCaptureProfile = expectedMagic == format::CAPTURE_PROFILE_PACKAGE_MAGIC;
    candidate->CanHaveRecordReadCompute = version >= format::RECORD_READER_PACKAGE_VERSION;
    candidate->CanHaveProgramCompute = version >= format::PROGRAM_COMPUTE_PACKAGE_VERSION;
    candidate->HasProgramNames = version >= format::PROGRAM_NAME_PACKAGE_VERSION;
    candidate->CanRefinePointShadowFaces = version >= format::POINT_SHADOW_FACE_PACKAGE_VERSION;
    candidate->CanSampleTerrainLayers = version >= format::TERRAIN_LAYER_PACKAGE_VERSION;
    candidate->CanHaveDirectionalNearCascades = version >= format::DIRECTIONAL_NEAR_PACKAGE_VERSION;
    candidate->HasRelativeSizes = version >= format::VIEW_PACKAGE_VERSION;
    candidate->HasSceneData = version >= format::SCENE_PACKAGE_VERSION;
    candidate->HasPersistentBuffers = version >= format::ORDERED_PACKAGE_VERSION;
    candidate->HasPixelBuffers = version >= format::PIXEL_BUFFER_PACKAGE_VERSION;
    candidate->HasForwardStages = version >= format::FORWARD_PACKAGE_VERSION;
    candidate->CanHaveForwardSurfaceCharts = version >= format::FORWARD_SURFACE_CHART_PACKAGE_VERSION;
    candidate->CanHaveDeferredProbeGBuffer = version >= format::DEFERRED_PROBE_GBUFFER_PACKAGE_VERSION;
    candidate->HasAtmosphereLighting = version >= format::ATMOSPHERE_LIGHTING_PACKAGE_VERSION;
    candidate->CanHaveDeferredSurfaceChartGBuffer = version >= format::DEFERRED_SURFACE_CHART_GBUFFER_PACKAGE_VERSION;
    // Earlier clustered deferred resolves read emitter records without the bounding-sphere header word.
    candidate->CanHaveClusteredDeferred = version >= format::RASTER_MESH_LIGHT_BOUND_PACKAGE_VERSION;
    candidate->HasRayTiles = version >= format::TILED_RAY_PACKAGE_VERSION;
    candidate->HasSceneWorkItems = version >= format::SCENE_WORK_ITEMS_PACKAGE_VERSION;
    candidate->CanHaveSceneColorInput = version >= format::SCENE_COLOR_INPUT_PACKAGE_VERSION;
    candidate->HasExplicitImageLaunchFields = version >= format::IMAGE_LAUNCH_PACKAGE_VERSION;
    candidate->CanHaveSceneStorageTexture = version >= format::STORAGE_TEXTURE_PACKAGE_VERSION;
    candidate->HasIndependentColorAccess = version >= format::SHADER_TEXTURE_ACCESS_PACKAGE_VERSION;
    candidate->HasExplicitNativeRayWorkgroup = version >= format::STORAGE_TEXTURE_PACKAGE_VERSION;
    candidate->CanHaveClusteredForward = version >= format::CLUSTERED_FORWARD_PACKAGE_VERSION;
    candidate->HasExplicitAccumulation = version >= format::ACCUMULATION_PACKAGE_VERSION;
    candidate->HasExplicitToneMapping = version >= format::TONE_MAPPING_PACKAGE_VERSION;
    candidate->HasBilinearUpscale = version >= format::BILINEAR_PACKAGE_VERSION;
    candidate->HasMetalFxSpatialUpscale = version >= format::METALFX_SPATIAL_PACKAGE_VERSION;
    candidate->HasDenoising = version >= format::DENOISING_PACKAGE_VERSION;
    candidate->HasToneMappingCurve = version >= format::RASTER_TONE_MAPPING_PACKAGE_VERSION;
    candidate->HasOpaqueGBuffer = version >= format::OPAQUE_GBUFFER_PACKAGE_VERSION;
    candidate->HasExplicitRayWorkgroup = version >= format::RAY_WORKGROUP_PACKAGE_VERSION;
    candidate->HasExplicitRayTraversal = version >= format::SOFTWARE_RAY_PACKAGE_VERSION;
    candidate->HasCustomRayTraversal = version >= format::CUSTOM_RAY_PACKAGE_VERSION;
    candidate->HasNativeRayPipeline = version >= format::NATIVE_RAY_PIPELINE_PACKAGE_VERSION;
    candidate->HasComputeBvhTraversal = version >= format::COMPUTE_BVH_PACKAGE_VERSION;
    candidate->HasNativeRay = version >= format::NATIVE_RAY_PACKAGE_VERSION;
    candidate->HasIndependentPrograms = version >= format::INDEPENDENT_PROGRAM_PACKAGE_VERSION;
    candidate->HasVisibilityFields = version >= format::VISIBILITY_PACKAGE_VERSION;
    candidate->Header.Version = format::VERSION;
    candidate->Header.ResourceCount = reader.ReadWord();
    candidate->Header.PassCount = reader.ReadWord();
    candidate->Header.CameraCount = reader.ReadWord();
    candidate->Header.UniformValueCount = reader.ReadWord();
    candidate->Header.UniformBindingCount = reader.ReadWord();
    candidate->Header.UniformBlockCount = reader.ReadWord();
    candidate->Header.UniformFieldCount = reader.ReadWord();
    const uint32 stageCount = reader.ReadWord();
    if (candidate->Header.ResourceCount > format::MAX_RESOURCES || candidate->Header.PassCount > format::MAX_PASSES ||
        candidate->Header.CameraCount > format::MAX_CAMERAS || stageCount > format::MAX_STAGES ||
        candidate->Header.UniformValueCount > format::MAX_UNIFORM_VALUES ||
        candidate->Header.UniformBindingCount > format::MAX_UNIFORM_BINDINGS ||
        candidate->Header.UniformBlockCount > format::MAX_UNIFORM_BLOCKS ||
        candidate->Header.UniformFieldCount > format::MAX_UNIFORM_FIELDS)
    {
        return RenderGraphPackageStatus::CapacityExceeded;
    }
    const std::span<const uint8> interfaceIdentity = reader.ReadIdentity();
    const std::span<const uint8> generationIdentity = reader.ReadIdentity();
    // Earlier packages name no separate vertex interface; theirs is the whole interface.
    const std::span<const uint8> vertexIdentity =
        version >= format::NAMED_UNIFORM_PACKAGE_VERSION ? reader.ReadIdentity() : interfaceIdentity;
    if (reader.IsOk() == false)
    {
        return RenderGraphPackageStatus::Malformed;
    }
    for (usize i = 0; i < format::IDENTITY_BYTES; ++i)
    {
        candidate->InterfaceIdentity[i] = interfaceIdentity[i];
        candidate->GenerationIdentity[i] = generationIdentity[i];
        candidate->VertexInterfaceIdentity[i] = vertexIdentity[i];
    }
    RenderGraphPackageStatus status = candidate->DecodeRecords(reader);
    if (status != RenderGraphPackageStatus::Ready)
    {
        return status;
    }
    status = candidate->DecodeUniforms(reader);
    if (status != RenderGraphPackageStatus::Ready)
    {
        return status;
    }
    status = candidate->DecodeStages(reader, stageCount);
    if (status != RenderGraphPackageStatus::Ready)
    {
        return status;
    }
    if (version >= format::NATIVE_GRAPH_RECORD_PACKAGE_VERSION)
    {
        candidate->NativeRecordStride = reader.ReadWord();
        const uint32 stride = candidate->NativeRecordStride;
        if (candidate->CanHaveRecordReadCompute == true)
        {
            candidate->RecordReaderMask = reader.ReadWord();
            constexpr uint32 MAX_RECORD_READER_MASK = (uint32{1} << format::MAX_RAY_PROGRAMS) - 1;
            if ((version == format::RECORD_READER_PACKAGE_VERSION &&
                 (stride == 0 || candidate->RecordReaderMask == 0)) ||
                (stride == 0 && candidate->RecordReaderMask != 0) ||
                candidate->RecordReaderMask > MAX_RECORD_READER_MASK)
            {
                return RenderGraphPackageStatus::Malformed;
            }
        }
        if (reader.IsOk() == false || stride > format::MAX_RAY_BUFFER_BYTES || stride % sizeof(uint32) != 0)
        {
            return RenderGraphPackageStatus::Malformed;
        }
        if (candidate->CanHaveRecordReadCompute == true && candidate->RecordReaderMask == 0)
        {
            for (const State::StageView& view : candidate->Stages[format::RECORD_READ_COMPUTE_STAGE_ROLE])
            {
                if (view.IsPresent == true)
                {
                    return RenderGraphPackageStatus::Malformed;
                }
            }
        }
        if (stride != 0)
        {
            constexpr usize METAL_TARGET = static_cast<usize>(format::ShaderTarget::Metal);
            constexpr usize COMPUTE_ROLE = static_cast<usize>(format::StageRole::PersistentRayCompute);
            if (candidate->RecordReaderMask != 0)
            {
                bool hasReaderArtifact = false;
                for (usize target = 0; target < format::SHADER_TARGET_COUNT; ++target)
                {
                    const State::StageView& writer = candidate->Stages[COMPUTE_ROLE][target];
                    const State::StageView& recordReader =
                        candidate->Stages[format::RECORD_READ_COMPUTE_STAGE_ROLE][target];
                    if (recordReader.IsPresent != writer.IsPresent ||
                        (recordReader.IsPresent == true && recordReader.WorkgroupSize != writer.WorkgroupSize))
                    {
                        return RenderGraphPackageStatus::Malformed;
                    }
                    hasReaderArtifact = hasReaderArtifact == true || recordReader.IsPresent == true;
                }
                if (hasReaderArtifact == false)
                {
                    return RenderGraphPackageStatus::Malformed;
                }
            }
            else if (candidate->Stages[COMPUTE_ROLE][METAL_TARGET].IsPresent == false ||
                     candidate->Stages[format::NATIVE_RAY_STAGE_ROLE][METAL_TARGET].IsPresent == false)
            {
                return RenderGraphPackageStatus::Malformed;
            }
            uint32 usedReaderMask = 0;
            uint32 resource = format::ABSENT;
            for (usize index = 0; index < candidate->Header.PassCount; ++index)
            {
                const format::Pass& pass = candidate->Passes[index];
                if (pass.Program != format::Technique::RayTracing)
                {
                    continue;
                }
                if (pass.Buffer1 >= candidate->Header.ResourceCount ||
                    (resource != format::ABSENT && resource != pass.Buffer1))
                {
                    return RenderGraphPackageStatus::Malformed;
                }
                resource = pass.Buffer1;
                if (pass.Traversal != format::RayTraversal::HardwarePipeline &&
                    pass.RayProgram < format::MAX_RAY_PROGRAMS)
                {
                    usedReaderMask |= (uint32{1} << pass.RayProgram) & candidate->RecordReaderMask;
                }
            }
            if (usedReaderMask != candidate->RecordReaderMask || resource == format::ABSENT ||
                candidate->Resources[resource].Kind != format::Aspect::Buffer ||
                candidate->Resources[resource].Width < stride)
            {
                return RenderGraphPackageStatus::Malformed;
            }
        }
    }
    if (version >= format::STORAGE_PACKAGE_VERSION)
    {
        candidate->StorageBufferCount = reader.ReadWord();
        if (candidate->NativeRecordStride != 0 && candidate->StorageBufferCount != 0)
        {
            return RenderGraphPackageStatus::Malformed;
        }
        if (candidate->StorageBufferCount > format::MAX_STORAGE_BUFFERS)
        {
            return RenderGraphPackageStatus::CapacityExceeded;
        }
        for (usize i = 0; i < candidate->StorageBufferCount; ++i)
        {
            format::StorageBuffer& storage = candidate->StorageBuffers[i];
            storage.Slot = reader.ReadWord();
            storage.Stride = reader.ReadWord();
            storage.Count = reader.ReadWord();
            storage.IsReadOnly = reader.ReadWord();
            constexpr uint32 WORD_BYTES = sizeof(uint32);
            if (reader.IsOk() == false || storage.Slot < format::FIRST_STORAGE_SLOT ||
                storage.Slot >= format::FIRST_STORAGE_SLOT + format::MAX_STORAGE_BUFFERS || storage.Stride == 0 ||
                storage.Stride > format::MAX_STORAGE_STRIDE || storage.Stride % WORD_BYTES != 0 ||
                storage.Count > format::MAX_STORAGE_ELEMENTS || storage.IsReadOnly > 1 ||
                (i != 0 && candidate->StorageBuffers[i - 1].Slot >= storage.Slot))
            {
                return RenderGraphPackageStatus::Malformed;
            }
        }
        if (candidate->StorageBufferCount != 0)
        {
            bool hasRay = false;
            for (usize i = 0; i < candidate->Header.PassCount; ++i)
            {
                hasRay = hasRay == true || candidate->Passes[i].Program == format::Technique::RayTracing;
            }
            if (hasRay == false)
            {
                return RenderGraphPackageStatus::Malformed;
            }
            for (const format::StageRole role : {format::StageRole::RayCompute,
                                                 format::StageRole::SceneRayCompute,
                                                 format::StageRole::NativeRayStages})
            {
                const usize index = static_cast<usize>(role);
                rhi::RasterShaderDescription description;
                SetRenderGraphRayInterface(description,
                                           rhi::ShaderStage::Compute,
                                           false,
                                           false,
                                           candidate->HasNativeRayQueries);
                for (usize i = 0; i < description.Bindings.GetSize(); ++i)
                {
                    candidate->Bindings[index][i] = description.Bindings[i];
                }
                const usize base = description.Bindings.GetSize();
                for (usize i = 0; i < candidate->StorageBufferCount; ++i)
                {
                    const format::StorageBuffer& storage = candidate->StorageBuffers[i];
                    candidate->Bindings[index][base + i] = {storage.Slot,
                                                            storage.IsReadOnly == 1
                                                                ? rhi::RasterBindingKind::StorageRead
                                                                : rhi::RasterBindingKind::StorageReadWrite,
                                                            rhi::RasterVisibility::Compute,
                                                            storage.Stride};
                }
                usize bindingCount = base + candidate->StorageBufferCount;
                bool hasVisibilityBuffer = false;
                for (usize i = 0; i < candidate->Header.PassCount; ++i)
                {
                    hasVisibilityBuffer =
                        hasVisibilityBuffer == true || candidate->Passes[i].Visibility != format::ABSENT;
                }
                if (hasVisibilityBuffer == true)
                {
                    SetRenderGraphRayInterface(description,
                                               rhi::ShaderStage::Compute,
                                               false,
                                               true,
                                               candidate->HasNativeRayQueries);
                    for (usize i = base; i < description.Bindings.GetSize(); ++i)
                    {
                        candidate->Bindings[index][bindingCount++] = description.Bindings[i];
                    }
                }
                candidate->BindingCounts[index] = bindingCount;
            }
        }
    }
    if (version >= format::LTC_TABLE_PACKAGE_VERSION)
    {
        const uint32 sceneResources = reader.ReadWord();
        if (reader.IsOk() == false ||
            (sceneResources &
             ~(format::SCENE_RESOURCE_LTC_TABLE | format::SCENE_RESOURCE_FAILURE_SUMMARY |
               (version >= format::LIGHT_TRANSFORMER_PACKAGE_VERSION ? format::SCENE_RESOURCE_LIGHT_TRANSFORMER : 0) |
               (version >= format::WORLD_FEATURE_PACKAGE_VERSION
                    ? format::SCENE_RESOURCE_ATMOSPHERE_SKY | format::SCENE_RESOURCE_AERIAL_PERSPECTIVE |
                          format::SCENE_RESOURCE_ANALYTIC_QUERIES | format::SCENE_RESOURCE_VOXEL_QUERIES |
                          format::SCENE_RESOURCE_HALF_PLANE_QUERIES | format::SCENE_RESOURCE_FIELD_QUERIES |
                          format::SCENE_RESOURCE_PLANAR_MASK_QUERIES | format::SCENE_RESOURCE_CONTOUR_QUERIES
                    : 0))) != 0)
        {
            return RenderGraphPackageStatus::Malformed;
        }
        candidate->HasLightTransformer = (sceneResources & format::SCENE_RESOURCE_LIGHT_TRANSFORMER) != 0;
        candidate->HasAtmosphereSky = (sceneResources & format::SCENE_RESOURCE_ATMOSPHERE_SKY) != 0;
        candidate->HasAerialPerspective = (sceneResources & format::SCENE_RESOURCE_AERIAL_PERSPECTIVE) != 0;
        candidate->HasFieldQueries = (sceneResources & format::SCENE_RESOURCE_FIELD_QUERIES) != 0;
        candidate->HasVoxelQueries = (sceneResources & format::SCENE_RESOURCE_VOXEL_QUERIES) != 0;
        candidate->HasAnalyticQueries = (sceneResources & format::SCENE_RESOURCE_ANALYTIC_QUERIES) != 0;
        candidate->HasHalfPlaneQueries = (sceneResources & format::SCENE_RESOURCE_HALF_PLANE_QUERIES) != 0;
        candidate->HasContourQueries = (sceneResources & format::SCENE_RESOURCE_CONTOUR_QUERIES) != 0;
        candidate->HasPlanarMaskQueries = (sceneResources & format::SCENE_RESOURCE_PLANAR_MASK_QUERIES) != 0;
        candidate->HasLtcTable = (sceneResources & format::SCENE_RESOURCE_LTC_TABLE) != 0;
        candidate->HasFailureSummary = (sceneResources & format::SCENE_RESOURCE_FAILURE_SUMMARY) != 0;
    }
    if (version >= format::CAPTURE_WARMUP_PACKAGE_VERSION)
    {
        for (uint32& count : candidate->CaptureWarmupSamples)
        {
            count = reader.ReadWord();
        }
        if (reader.IsOk() == false)
        {
            return RenderGraphPackageStatus::Malformed;
        }
    }
    if (version >= format::RECIPE_KEY_PACKAGE_VERSION)
    {
        status = candidate->DecodeRecipeKeys(reader);
        if (status != RenderGraphPackageStatus::Ready)
        {
            return status;
        }
    }
    if (version >= format::NAMED_PACKAGE_VERSION)
    {
        for (uint32 index = 0; index < candidate->Header.PassCount; ++index)
        {
            const uint32 length = reader.ReadWord();
            if (length == 0 || length > format::MAX_PASS_NAME_BYTES)
            {
                return RenderGraphPackageStatus::Malformed;
            }
            const std::span<const uint8> name = reader.ReadPadded(length);
            rhi::GpuScopeDescription validated;
            candidate->PassNames[index] = {reinterpret_cast<const char*>(name.data()), name.size()};
            if (reader.IsOk() == false || rhi::MakeGpuScope(index + 1, candidate->PassNames[index], validated) == false)
            {
                return RenderGraphPackageStatus::Malformed;
            }
        }
        candidate->HasPassNames = true;
    }
    if (version >= format::SAMPLED_TEXTURES_PACKAGE_VERSION ||
        (version >= format::SHADER_TEXTURE_ACCESS_PACKAGE_VERSION && reader.IsComplete() == false))
    {
        for (uint32 index = 0; index < candidate->Header.PassCount; ++index)
        {
            format::Pass& pass = candidate->Passes[index];
            uint32 count = 0;
            for (uint32 slot = 0; slot < format::MAX_SHADER_TEXTURES; ++slot)
            {
                const uint32 resource = reader.ReadWord();
                if (resource != format::ABSENT)
                {
                    if (slot != count || resource >= candidate->Header.ResourceCount ||
                        pass.Program != format::Technique::RayTracing)
                    {
                        return RenderGraphPackageStatus::Malformed;
                    }
                    ++count;
                }
                pass.ShaderTextures[slot] = resource;
            }
            if (count > candidate->ShaderTextureCount)
            {
                candidate->ShaderTextureCount = count;
            }
        }
        if ((candidate->ShaderTextureCount == 0 && version < format::SAMPLED_TEXTURES_PACKAGE_VERSION) ||
            (candidate->ShaderTextureCount != 0 && candidate->HasSceneStorageTexture == true))
        {
            return RenderGraphPackageStatus::Malformed;
        }
    }
    if (version >= format::SAMPLED_TEXTURES_PACKAGE_VERSION)
    {
        for (uint32 index = 0; index < candidate->Header.PassCount; ++index)
        {
            format::Pass& pass = candidate->Passes[index];
            uint32 count = format::GetSampledTextureCount(pass);
            for (uint32 slot = 1; slot < format::MAX_SAMPLED_TEXTURES; ++slot)
            {
                const uint32 resource = reader.ReadWord();
                if (resource != format::ABSENT)
                {
                    if (count != slot || resource >= candidate->Header.ResourceCount)
                    {
                        return RenderGraphPackageStatus::Malformed;
                    }
                    ++count;
                }
                pass.AdditionalSampledTextures[slot - 1] = resource;
            }
            if (count > candidate->SampledTextureCount)
            {
                candidate->SampledTextureCount = count;
            }
        }
        if (candidate->SampledTextureCount <= 1 && version < format::SHADER_TEXTURE_CLEAR_PACKAGE_VERSION)
        {
            return RenderGraphPackageStatus::Malformed;
        }
    }
    if (version >= format::SHADER_TEXTURE_CLEAR_PACKAGE_VERSION)
    {
        for (uint32 index = 0; index < candidate->Header.PassCount; ++index)
        {
            format::Pass& pass = candidate->Passes[index];
            pass.ShaderTextureClearMask = reader.ReadWord();
            if ((pass.ShaderTextureClearMask >> format::GetShaderTextureCount(pass)) != 0)
            {
                return RenderGraphPackageStatus::Malformed;
            }
        }
    }
    if (version >= format::PROGRAM_COMPUTE_PACKAGE_VERSION)
    {
        candidate->ProgramComputeMask = reader.ReadWord();
        if (version == format::PROGRAM_COMPUTE_PACKAGE_VERSION && candidate->ProgramComputeMask == 0)
        {
            return RenderGraphPackageStatus::Malformed;
        }
        status = candidate->ValidateProgramComputes();
        if (status != RenderGraphPackageStatus::Ready)
        {
            return status;
        }
    }
    if (version >= format::COLOR_ENCODING_PACKAGE_VERSION)
    {
        for (usize index = 0; index < candidate->Header.ResourceCount; ++index)
        {
            const uint32 encoding = reader.ReadWord();
            format::Resource& resource = candidate->Resources[index];
            if (encoding > static_cast<uint32>(format::ColorEncoding::Rgba16Float) ||
                (encoding != 0 && (resource.Kind != format::Aspect::Color || resource.IsSurface != 0)))
            {
                return RenderGraphPackageStatus::Malformed;
            }
            resource.Encoding = static_cast<format::ColorEncoding>(encoding);
        }
    }
    if (version >= format::DRAW_SELECTION_PACKAGE_VERSION)
    {
        for (usize index = 0; index < candidate->Header.PassCount; ++index)
        {
            format::Pass& pass = candidate->Passes[index];
            pass.Selection = static_cast<format::DrawSelection>(reader.ReadWord());
            if (format::IsDrawSelectionValid(pass) == false)
            {
                return RenderGraphPackageStatus::Malformed;
            }
        }
    }
    if (version >= format::SPATIAL_ANTIALIASING_PACKAGE_VERSION)
    {
        for (usize index = 0; index < candidate->Header.PassCount; ++index)
        {
            format::Pass& pass = candidate->Passes[index];
            pass.Antialiasing = static_cast<format::SpatialAntialiasing>(reader.ReadWord());
            if (format::IsAntialiasingAdmitted(pass) == false)
            {
                return RenderGraphPackageStatus::Malformed;
            }
        }
    }
    if (version >= format::SCENE_DOMAIN_PACKAGE_VERSION)
    {
        for (usize index = 0; index < candidate->Header.PassCount; ++index)
        {
            format::Pass& pass = candidate->Passes[index];
            pass.SceneIntent = reader.ReadWord();
            pass.SceneService = reader.ReadWord();
        }
        if (internal::AreSceneDomainsConsistent({candidate->Passes.GetData(), candidate->Header.PassCount}) == false)
        {
            return RenderGraphPackageStatus::Malformed;
        }
    }
    if (version >= format::EXTERNAL_INPUT_PACKAGE_VERSION)
    {
        status = candidate->DecodeExternalInputs(reader);
        if (status != RenderGraphPackageStatus::Ready)
        {
            return status;
        }
    }
    if (reader.IsComplete() == false)
    {
        return RenderGraphPackageStatus::Malformed;
    }
    for (uint32 i = 0; i < format::VISIBILITY_INPUT_COUNT; ++i)
    {
        candidate->Inputs[i] = {i,
                                i == 0                           ? rhi::RasterVertexFormat::Float3
                                : i < format::STATIC_INPUT_COUNT ? rhi::RasterVertexFormat::Float4
                                                                 : rhi::RasterVertexFormat::Float2};
    }
    if (version < format::NATIVE_RAY_PACKAGE_VERSION)
    {
        for (uint32 pass = 0; pass < candidate->Header.PassCount; ++pass)
        {
            if (candidate->Passes[pass].Program == format::Technique::RayTracing)
            {
                return RenderGraphPackageStatus::UnsupportedVersion;
            }
        }
    }
    if (candidate->HasExplicitAccumulation == false)
    {
        const usize persistentRole = static_cast<usize>(format::StageRole::PersistentRayCompute);
        bool hasPersistentKernel = false;
        for (usize target = 0; target < format::SHADER_TARGET_COUNT; ++target)
        {
            hasPersistentKernel = hasPersistentKernel == true || candidate->Stages[persistentRole][target].IsPresent;
        }
        if (hasPersistentKernel == true)
        {
            for (usize pass = 0; pass < candidate->Header.PassCount; ++pass)
            {
                candidate->Passes[pass].AccumulationSamples = 0;
            }
        }
    }
    if (candidate->HasExplicitToneMapping == false)
    {
        bool hasSceneKernel = false;
        for (usize target = 0; target < format::SHADER_TARGET_COUNT; ++target)
        {
            hasSceneKernel =
                hasSceneKernel == true ||
                candidate->Stages[static_cast<usize>(format::StageRole::SceneRayCompute)][target].IsPresent == true ||
                candidate->Stages[static_cast<usize>(format::StageRole::PersistentRayCompute)][target].IsPresent ==
                    true;
        }
        for (usize pass = 0; pass < candidate->Header.PassCount; ++pass)
        {
            if (candidate->Passes[pass].Program == format::Technique::RayTracing && hasSceneKernel == true)
            {
                candidate->Passes[pass].ToneMappingExposure = 1;
            }
        }
    }
    candidate->DeriveBindings();
    if (candidate->HasLtcTable == true || candidate->HasFailureSummary == true || candidate->HasAtmosphereSky == true ||
        candidate->HasAerialPerspective == true || candidate->SampledTextureCount != 0 ||
        candidate->HasSceneStorageTexture == true || candidate->NativeRecordStride != 0 ||
        candidate->ShaderTextureCount != 0 || candidate->KernelExternalInputCount != 0)
    {
        status = candidate->AppendSceneResourceBindings();
        if (status != RenderGraphPackageStatus::Ready)
        {
            return status;
        }
    }
    mState.Swap(candidate);
    return RenderGraphPackageStatus::Ready;
}
bool RenderGraphPackage::IsLoaded() const noexcept
{
    return mState.Get() != nullptr;
}
bool RenderGraphPackage::IsRayPathCapture() const noexcept
{
    return mState.Get() != nullptr && mState->IsRayPathCapture == true;
}
bool RenderGraphPackage::IsCaptureProfile() const noexcept
{
    return mState.Get() != nullptr && mState->IsCaptureProfile == true;
}
void RenderGraphPackage::BypassDenoising() noexcept
{
    if (mState.Get() == nullptr)
    {
        return;
    }
    for (uint32 i = 0; i < mState->Header.PassCount; ++i)
    {
        mState->Passes[i].DenoisingQuality = 0;
    }
}
bool RenderGraphPackage::UseMetalLibraries(BorrowedView<const RenderGraphMetalLibrary> libraries) noexcept
{
    if (mState.Get() == nullptr || libraries.IsValid() == false)
    {
        return false;
    }
    constexpr usize METAL_TARGET = static_cast<usize>(format::ShaderTarget::Metal);
    StaticArray<BorrowedView<const uint8>, format::STAGE_ROLE_COUNT> matches{};
    bool hasMetalStage = false;
    for (usize role = 0; role < format::STAGE_ROLE_COUNT; ++role)
    {
        const State::StageView& stage = mState->Stages[role][METAL_TARGET];
        if (stage.IsPresent == false)
        {
            continue;
        }
        hasMetalStage = true;
        const Sha256Digest source =
            ComputeSha256({reinterpret_cast<const uint8*>(stage.Text.data()), stage.Text.size()});
        for (const RenderGraphMetalLibrary& library : libraries)
        {
            if (library.SourceSha256 == source && library.EntryName == stage.Entry)
            {
                matches[role] = library.Bytes;
                break;
            }
        }
        if (matches[role].IsEmpty() == true)
        {
            return false;
        }
    }
    if (hasMetalStage == false)
    {
        return false;
    }
    for (usize role = 0; role < format::STAGE_ROLE_COUNT; ++role)
    {
        mState->Stages[role][METAL_TARGET].MetalLibrary = matches[role];
    }
    return true;
}
bool RenderGraphPackage::HasOnlySpirvModules(BorrowedView<const RenderGraphSpirvModule> modules) const noexcept
{
    if (mState.Get() == nullptr || modules.IsValid() == false || modules.IsEmpty() == true)
    {
        return false;
    }
    constexpr usize SPIRV_TARGET = static_cast<usize>(format::ShaderTarget::Spirv);
    StaticArray<Sha256Digest, format::STAGE_ROLE_COUNT> digests{};
    for (usize role = 0; role < format::STAGE_ROLE_COUNT; ++role)
    {
        const State::StageView& stage = mState->Stages[role][SPIRV_TARGET];
        if (stage.IsPresent == false)
        {
            continue;
        }
        // Decoded words are in host order, which is little-endian on every supported device.
        digests[role] = ComputeSha256(
            {reinterpret_cast<const uint8*>(stage.Words.GetData()), stage.Words.GetSize() * sizeof(uint32)});
        bool isNamed = false;
        for (const RenderGraphSpirvModule& module : modules)
        {
            isNamed |= module.Sha256 == digests[role] && module.EntryName == stage.Entry;
        }
        if (isNamed == false)
        {
            return false;
        }
    }
    for (const RenderGraphSpirvModule& module : modules)
    {
        bool isCarried = false;
        for (usize role = 0; role < format::STAGE_ROLE_COUNT; ++role)
        {
            const State::StageView& stage = mState->Stages[role][SPIRV_TARGET];
            isCarried |= stage.IsPresent == true && module.Sha256 == digests[role] && module.EntryName == stage.Entry;
        }
        if (isCarried == false)
        {
            return false;
        }
    }
    return true;
}
RenderGraphPlan RenderGraphPackage::GetPlan() const noexcept
{
    if (mState.Get() == nullptr)
    {
        return {};
    }
    const State& state = *mState;
    return {state.Header,
            {state.Resources.GetData(), state.Header.ResourceCount},
            {state.Cameras.GetData(), state.Header.CameraCount},
            {state.Passes.GetData(), state.Header.PassCount},
            {state.UniformBindings.GetData(), state.Header.UniformBindingCount},
            {state.UniformBlocks.GetData(), state.Header.UniformBlockCount},
            {state.UniformFields.GetData(), state.Header.UniformFieldCount},
            state.HasPassNames == true
                ? BorrowedView<const BorrowedView<const char>>{state.PassNames.GetData(), state.Header.PassCount}
                : BorrowedView<const BorrowedView<const char>>{},
            {state.StorageBuffers.GetData(), state.StorageBufferCount},
            {state.ExternalInputs.GetData(), state.ExternalInputCount},
            {state.ExternalInputNames.GetData(), state.ExternalInputCount}};
}
RenderGraphMissingCapabilities
RenderGraphPackage::GetMissingBrowserCapabilities(const rhi::DeviceInfo& information) const noexcept
{
    RenderGraphMissingCapabilities missing;
    if (mState.Get() == nullptr)
    {
        missing.IsCookedShaderMissing = true;
        return missing;
    }
    const State& state = *mState;
    const RenderGraphPlan plan = GetPlan();
    const usize target =
        static_cast<usize>(information.Startup.SelectedBackend == rhi::Backend::WebGL2 ? format::ShaderTarget::GlslEs
                                                                                       : format::ShaderTarget::Wgsl);
    const auto hasStage = [&state, target](format::StageRole role) noexcept {
        return state.Stages[static_cast<usize>(role)][target].IsPresent;
    };
    const bool hasComputePass = UsesRayTracing(plan);
    if (hasComputePass == true)
    {
        missing.IsComputeDispatchMissing = information.Enabled.Compute == false;
        missing.IsWritableStorageMissing = information.Profile.Compute.MaxStorageBindings == 0;
        missing.IsNativeRayTracingMissing = RequiresHardwareRayTracing(plan);
        missing.IsCookedShaderMissing = hasStage(format::StageRole::RayCompute) == false &&
                                        hasStage(format::StageRole::SceneRayCompute) == false &&
                                        hasStage(format::StageRole::PersistentRayCompute) == false;
    }
    for (const format::Pass& pass : plan.Passes)
    {
        if (pass.Program == format::Technique::MetalFxSpatialUpscale ||
            pass.Program == format::Technique::MetalFxSpatialPerceptualUpscale)
        {
            missing.IsMetalFxSpatialMissing = true;
        }
        if (pass.Program != format::Technique::RayTracing && format::IsImageTechnique(pass.Program) == false)
        {
            const usize vertex = format::GetRasterStageRole(pass.Program, 0);
            const usize fragment = format::GetRasterStageRole(pass.Program, 1);
            missing.IsCookedShaderMissing = missing.IsCookedShaderMissing == true ||
                                            state.Stages[vertex][target].IsPresent == false ||
                                            state.Stages[fragment][target].IsPresent == false;
        }
    }
    if (information.Profile.Formats[static_cast<usize>(rhi::RasterFormat::Rgba16Float)].Uses.ColorAttachment == false)
    {
        for (const format::Resource& resource : plan.Resources)
        {
            if (resource.Encoding == format::ColorEncoding::Rgba16Float)
            {
                missing.IsRgba16FloatAttachmentMissing = true;
                break;
            }
        }
        for (const State::StageView& stage : state.Stages[format::DEFERRED_STAGE_ROLE_FIRST])
        {
            missing.IsRgba16FloatAttachmentMissing =
                missing.IsRgba16FloatAttachmentMissing == true || stage.IsPresent == true;
        }
    }
    return missing;
}

bool RenderGraphPackage::HasLightTransformer() const noexcept
{
    return mState.Get() != nullptr && mState->HasLightTransformer == true;
}
RenderGraphPrograms RenderGraphPackage::GetPrograms(const rhi::RasterShaderDescription& compositeVertex,
                                                    const rhi::RasterShaderDescription& compositeFragment,
                                                    bool shouldPrepareAsynchronously) const noexcept
{
    RenderGraphPrograms result;
    result.CompositeVertex = compositeVertex;
    result.CompositeFragment = compositeFragment;
    result.CompositeVertex.ShouldPrepareAsynchronously = shouldPrepareAsynchronously;
    result.CompositeFragment.ShouldPrepareAsynchronously = shouldPrepareAsynchronously;
    if (mState.Get() == nullptr)
    {
        return result;
    }
    const State& state = *mState;
    result.CaptureWarmupSamples = state.CaptureWarmupSamples;
    result.RecipeKeys = state.RecipeKeys;
    result.HasRayPathCapture = state.IsRayPathCapture;
    result.HasLtcTable = state.HasLtcTable;
    result.HasAtmosphereSky = state.HasAtmosphereSky;
    result.HasAerialPerspective = state.HasAerialPerspective;
    result.HasVoxelQueries = state.HasVoxelQueries;
    result.HasFieldQueries = state.HasFieldQueries;
    result.HasAnalyticQueries = state.HasAnalyticQueries;
    result.HasHalfPlaneQueries = state.HasHalfPlaneQueries;
    result.HasContourQueries = state.HasContourQueries;
    result.HasPlanarMaskQueries = state.HasPlanarMaskQueries;
    result.HasLightTransformer = state.HasLightTransformer;
    result.HasRayTiles = state.HasRayTiles;
    for (const State::StageView& view : state.Stages[format::CLUSTERED_FORWARD_FRAGMENT_ROLE])
    {
        result.HasClusteredForward = result.HasClusteredForward == true || view.IsPresent == true;
    }
    for (const State::StageView& view : state.Stages[format::DEFERRED_STAGE_ROLE_FIRST])
    {
        result.HasClusteredDeferred = result.HasClusteredDeferred == true || view.IsPresent == true;
    }
    result.HasPointShadowFaceRefinement =
        result.HasClusteredDeferred == true && state.CanRefinePointShadowFaces == true;
    result.HasTerrainLayers = state.CanSampleTerrainLayers;
    result.HasDirectionalNearCascades =
        result.HasClusteredDeferred == true && state.CanHaveDirectionalNearCascades == true;
    for (usize pass = 0; pass < state.Header.PassCount; ++pass)
    {
        result.HasVisibilityBuffer =
            result.HasVisibilityBuffer == true || state.Passes[pass].Visibility != format::ABSENT;
    }
    StaticArray<rhi::RasterShaderDescription*, format::LEGACY_STAGE_ROLE_COUNT> members{{&result.ColorVertex,
                                                                                         &result.ColorFragment,
                                                                                         &result.DepthVertex,
                                                                                         &result.DepthFragment,
                                                                                         &result.MaskedColorVertex,
                                                                                         &result.MaskedColorFragment,
                                                                                         &result.MaskedDepthVertex,
                                                                                         &result.MaskedDepthFragment,
                                                                                         &result.RayCompute,
                                                                                         &result.RayImageVertex,
                                                                                         &result.RayImageFragment,
                                                                                         &result.RayCompute}};
    const StaticArray<rhi::RasterShaderDescription*, format::FORWARD_STAGE_ROLE_COUNT> forwardMembers{
        {&result.ForwardVertex,
         &result.ForwardFragment,
         &result.ForwardShadow,
         &result.LightingVertex,
         &result.LightingFragment,
         &result.LightingShadow},
    };
    const StaticArray<rhi::RasterShaderDescription*,
                      format::RECORD_READ_COMPUTE_STAGE_ROLE - format::DEFERRED_STAGE_ROLE_FIRST>
        deferredMembers{{&result.DeferredGBufferFragment,
                         &result.DeferredLightingVertex,
                         &result.DeferredLightingFragment,
                         &result.DeferredDepthCopyFragment,
                         &result.DeferredOpaqueGBufferFragment,
                         &result.ForwardSurfaceChartFragment,
                         &result.ForwardFragment,
                         &result.DeferredProbeGBufferFragment,
                         &result.DeferredSurfaceChartGBufferFragment}};
    result.RecordReaderMask = state.RecordReaderMask;
    result.ProgramComputeMask = state.ProgramComputeMask;
    for (usize role = 0; role < format::STAGE_ROLE_COUNT; ++role)
    {
        if (role >= format::RAY_PROGRAM_COMPUTE_STAGE_ROLE_FIRST && role < format::ATMOSPHERE_LIGHTING_STAGE_ROLE)
        {
            // A per-program kernel replaces only the artifact of RayCompute or RecordReadCompute.
            rhi::ShaderDescription& artifact =
                result.ProgramComputeArtifacts[role - format::RAY_PROGRAM_COMPUTE_STAGE_ROLE_FIRST];
            const StaticArray<State::StageView, format::SHADER_TARGET_COUNT>& views = state.Stages[role];
            artifact.Stage = rhi::ShaderStage::Compute;
            artifact.DebugName = state.ProgramNames[role];
            const State::StageView& metal = views[static_cast<usize>(format::ShaderTarget::Metal)];
            const State::StageView& spirv = views[static_cast<usize>(format::ShaderTarget::Spirv)];
            const State::StageView& wgsl = views[static_cast<usize>(format::ShaderTarget::Wgsl)];
            const State::StageView& dxil = views[static_cast<usize>(format::ShaderTarget::Dxil)];
            if (metal.IsPresent == true)
            {
                artifact.Msl = metal.Text;
                artifact.MslEntry = metal.Entry;
                artifact.MetalLibrary = metal.MetalLibrary;
            }
            if (spirv.IsPresent == true)
            {
                artifact.Spirv = {spirv.Words.GetData(), spirv.Words.GetSize()};
                artifact.SpirvEntry = spirv.Entry;
            }
            if (wgsl.IsPresent == true)
            {
                artifact.Wgsl = wgsl.Text;
                artifact.WgslEntry = wgsl.Entry;
            }
            if (dxil.IsPresent == true)
            {
                artifact.Dxil = {dxil.Binary.data(), dxil.Binary.size()};
                artifact.DxilEntry = dxil.Entry;
            }
            continue;
        }
        const bool isRecordReader = role == format::RECORD_READ_COMPUTE_STAGE_ROLE;
        rhi::RasterShaderDescription& description =
            role == format::ATMOSPHERE_LIGHTING_STAGE_ROLE ? result.DeferredAtmosphereLightingFragment
            : isRecordReader == true                       ? result.RecordReadCompute
            : role >= format::DEFERRED_STAGE_ROLE_FIRST    ? *deferredMembers[role - format::DEFERRED_STAGE_ROLE_FIRST]
            : role == format::FORWARD_DEPTH_STAGE_ROLE     ? result.ForwardDepth
            : role == format::CLUSTERED_FORWARD_FRAGMENT_ROLE ? result.ForwardFragment
            : role == format::NATIVE_RAY_STAGE_ROLE           ? result.NativeRayStages
            : role >= format::FORWARD_STAGE_ROLE_FIRST        ? *forwardMembers[role - format::FORWARD_STAGE_ROLE_FIRST]
            : role == static_cast<usize>(format::StageRole::PersistentRayCompute) ? result.RayCompute
            : role < format::LEGACY_STAGE_ROLE_COUNT
                ? *members[role]
                : result.AdditionalRasterStages[role - format::LEGACY_STAGE_ROLE_COUNT];
        description.ShouldPrepareAsynchronously = shouldPrepareAsynchronously;
        description.Artifact.DebugName = state.ProgramNames[role];
        const StaticArray<State::StageView, format::SHADER_TARGET_COUNT>& views = state.Stages[role];
        bool hasArtifact = false;
        for (const State::StageView& view : views)
        {
            hasArtifact = hasArtifact == true || view.IsPresent == true;
        }
        // Like a compiled header, a role the generation does not carry stays an empty description.
        if (hasArtifact == false)
        {
            continue;
        }
        const bool isRayRole =
            (role >= static_cast<uint32>(format::StageRole::RayCompute) && role < format::LEGACY_STAGE_ROLE_COUNT) ||
            role == static_cast<uint32>(format::StageRole::PersistentRayCompute) ||
            role == format::NATIVE_RAY_STAGE_ROLE || role == format::RECORD_READ_COMPUTE_STAGE_ROLE;
        const bool isVertex = isRayRole == true ? role == static_cast<uint32>(format::StageRole::RayImageVertex)
                                                : role % format::TECHNIQUE_STAGE_COUNT == 0;
        description.Artifact.Stage = isVertex == true ? rhi::ShaderStage::Vertex : rhi::ShaderStage::Fragment;
        if (isVertex == true)
        {
            if (isRayRole == false && role < format::FORWARD_STAGE_ROLE_FIRST)
            {
                usize inputCount = 0;
                for (const State::StageView& view : views)
                {
                    if (view.IsPresent == true)
                    {
                        inputCount = view.InputCount;
                    }
                }
                description.Inputs = {state.Inputs.GetData(), inputCount};
            }
        }
        if (isRayRole == true)
        {
            const bool isPersistentCompute =
                role == static_cast<usize>(format::StageRole::PersistentRayCompute) || isRecordReader == true ||
                (role == format::NATIVE_RAY_STAGE_ROLE && result.HasPersistentRayBuffers == true);
            description.Artifact.HasNativeRayStages = role == format::NATIVE_RAY_STAGE_ROLE;
            const bool isSceneCompute = role == static_cast<usize>(format::StageRole::SceneRayCompute) ||
                                        isPersistentCompute == true || role == format::NATIVE_RAY_STAGE_ROLE;
            result.HasPersistentRayBuffers = result.HasPersistentRayBuffers == true || isPersistentCompute == true;
            result.HasSceneShaderInterface = result.HasSceneShaderInterface == true || isSceneCompute == true;
            description.Artifact.Stage =
                (role == static_cast<usize>(format::StageRole::RayCompute) || isSceneCompute == true)
                    ? rhi::ShaderStage::Compute
                : isVertex == true ? rhi::ShaderStage::Vertex
                                   : rhi::ShaderStage::Fragment;
            SetRenderGraphRayInterface(description,
                                       description.Artifact.Stage,
                                       isPersistentCompute,
                                       result.HasVisibilityBuffer,
                                       state.HasNativeRayQueries);
            if (description.Artifact.Stage == rhi::ShaderStage::Compute &&
                (role == format::NATIVE_RAY_STAGE_ROLE ? state.HasExplicitNativeRayWorkgroup
                                                       : state.HasExplicitRayWorkgroup) == true)
            {
                for (const State::StageView& view : views)
                {
                    if (view.IsPresent == true)
                    {
                        for (usize axis = 0; axis < format::RAY_WORKGROUP_DIMENSIONS; ++axis)
                        {
                            description.WorkgroupSize[axis] = view.WorkgroupSize[axis];
                        }
                    }
                }
            }
        }
        if (role == format::FORWARD_REALTIME_STAGE_ROLE)
        {
            bool hasRealtime = false;
            for (const State::StageView& view : views)
            {
                hasRealtime = hasRealtime == true || view.IsPresent == true;
            }
            if (hasRealtime == false)
            {
                continue;
            }
        }
        if ((role >= format::FORWARD_STAGE_ROLE_FIRST && role < format::NATIVE_RAY_STAGE_ROLE) ||
            role == format::CLUSTERED_FORWARD_FRAGMENT_ROLE || role == format::FORWARD_DEPTH_STAGE_ROLE ||
            (role >= format::DEFERRED_STAGE_ROLE_FIRST && isRecordReader == false))
        {
            SetRenderGraphForwardInterface(description,
                                           role == format::CLUSTERED_FORWARD_FRAGMENT_ROLE
                                               ? format::StageRole::ForwardFragment
                                               : static_cast<format::StageRole>(role),
                                           result.HasClusteredForward);
        }
        if (state.BindingCounts[role] != 0)
        {
            description.Bindings = {state.Bindings[role].GetData(), state.BindingCounts[role]};
        }
        const State::StageView& metal = views[static_cast<usize>(format::ShaderTarget::Metal)];
        const State::StageView& spirv = views[static_cast<usize>(format::ShaderTarget::Spirv)];
        const State::StageView& wgsl = views[static_cast<usize>(format::ShaderTarget::Wgsl)];
        const State::StageView& glsl = views[static_cast<usize>(format::ShaderTarget::GlslEs)];
        const State::StageView& dxil = views[static_cast<usize>(format::ShaderTarget::Dxil)];
        for (usize slot = 0; slot < rhi::RASTER_BINDING_COUNT; ++slot)
        {
            description.TextureNames[slot] = glsl.TextureNames[slot];
            description.TextureSamplers[slot] = glsl.TextureSamplers[slot];
        }
        if (metal.IsPresent == true)
        {
            description.Artifact.Msl = metal.Text;
            description.Artifact.MslEntry = metal.Entry;
            description.Artifact.MetalLibrary = metal.MetalLibrary;
        }
        if (spirv.IsPresent == true)
        {
            description.Artifact.Spirv = {spirv.Words.GetData(), spirv.Words.GetSize()};
            description.Artifact.SpirvEntry = spirv.Entry;
        }
        if (wgsl.IsPresent == true)
        {
            description.Artifact.Wgsl = wgsl.Text;
            description.Artifact.WgslEntry = wgsl.Entry;
        }
        if (dxil.IsPresent == true)
        {
            description.Artifact.Dxil = {dxil.Binary.data(), dxil.Binary.size()};
            description.Artifact.DxilEntry = dxil.Entry;
        }
        if (glsl.IsPresent == true)
        {
            description.Artifact.GlslEs = glsl.Text;
            description.Artifact.GlslEsEntry = glsl.Entry;
            for (usize slot = 0; slot < rhi::RASTER_BINDING_COUNT; ++slot)
            {
                description.UniformBlocks[slot] = glsl.Blocks[slot];
            }
        }
    }
    return result;
}
BorrowedView<const uint8> RenderGraphPackage::GetInterfaceIdentity() const noexcept
{
    return mState.Get() == nullptr
               ? BorrowedView<const uint8>{}
               : BorrowedView<const uint8>{mState->InterfaceIdentity.GetData(), format::IDENTITY_BYTES};
}
BorrowedView<const uint8> RenderGraphPackage::GetVertexInterfaceIdentity() const noexcept
{
    return mState.Get() == nullptr
               ? BorrowedView<const uint8>{}
               : BorrowedView<const uint8>{mState->VertexInterfaceIdentity.GetData(), format::IDENTITY_BYTES};
}
BorrowedView<const uint8> RenderGraphPackage::GetGenerationIdentity() const noexcept
{
    return mState.Get() == nullptr
               ? BorrowedView<const uint8>{}
               : BorrowedView<const uint8>{mState->GenerationIdentity.GetData(), format::IDENTITY_BYTES};
}
void RenderGraphPackage::Reset() noexcept
{
    mState.Reset();
}

namespace
{
/// One staged or active generation. Graph is declared after Package, so it is
/// destroyed first and never outlives the artifacts it was initialized from.
struct Generation final
{
    core::UniquePtr<RenderGraphPackage> Package;
    RenderGraph Graph;
    uint64 Serial = 0;
    uint64 SceneRevision = 0;
    bool IsSetupReady = false;
};
bool AreIdentitiesEqual(BorrowedView<const uint8> left,
                        const StaticArray<uint8, format::IDENTITY_BYTES>& right) noexcept
{
    bool isEqual = left.GetSize() == format::IDENTITY_BYTES;
    for (usize i = 0; isEqual == true && i < format::IDENTITY_BYTES; ++i)
    {
        isEqual = left[i] == right[i];
    }
    return isEqual;
}
} // namespace

bool RequiresHardwareRayTracing(const RenderGraphPlan& plan) noexcept
{
    for (usize i = 0; i < plan.Passes.GetSize(); ++i)
    {
        if (plan.Passes[i].Program == format::Technique::RayTracing &&
            (plan.Passes[i].Traversal == format::RayTraversal::NativeQuery ||
             plan.Passes[i].Traversal == format::RayTraversal::HardwarePipeline))
        {
            return true;
        }
    }
    return false;
}
bool RequiresNativeRayPipeline(const RenderGraphPlan& plan) noexcept
{
    for (usize index = 0; index < plan.Passes.GetSize(); ++index)
    {
        const format::Pass& pass = plan.Passes[index];
        if (pass.Program == format::Technique::RayTracing && pass.Traversal == format::RayTraversal::HardwarePipeline)
        {
            return true;
        }
    }
    return false;
}
bool UsesRayTracing(const RenderGraphPlan& plan) noexcept
{
    for (usize index = 0; index < plan.Passes.GetSize(); ++index)
    {
        if (plan.Passes[index].Program == format::Technique::RayTracing)
        {
            return true;
        }
    }
    return false;
}
bool RequiresDenoising(const RenderGraphPlan& plan) noexcept
{
    for (usize i = 0; i < plan.Passes.GetSize(); ++i)
    {
        if (plan.Passes[i].DenoisingQuality != 0)
        {
            return true;
        }
    }
    return false;
}
bool IsDenoisingAvailable() noexcept
{
    return internal::IsGpuDenoisingAvailable();
}
Status SelectRenderGraphRenderer(rhi::DeviceHandle device,
                                 RenderGraphPreference preference,
                                 RenderGraphRenderer& outRenderer) noexcept
{
    if (preference != RenderGraphPreference::Automatic && preference != RenderGraphPreference::ForceRaster)
    {
        return Status::InvalidDescription;
    }
    rhi::RayCapabilities rayCapabilities;
    Status status = rhi::GetRayCapabilities(device, rayCapabilities);
    if (status != Status::Ready && status != Status::Unsupported)
    {
        return status;
    }
    RenderGraphRenderer selected = RenderGraphRenderer::Raster;
    if (preference == RenderGraphPreference::Automatic && status == Status::Ready &&
        rayCapabilities.StaticTriangles == true && rayCapabilities.InlineQueries == true)
    {
        rhi::ComputeCapabilities computeCapabilities;
        status = rhi::GetComputeCapabilities(device, computeCapabilities);
        if (status != Status::Ready && status != Status::Unsupported)
        {
            return status;
        }
        if (status == Status::Ready && computeCapabilities.MaxWorkgroupSize[0] >= LUDUS_GPU_PREVIEW_GROUP_WIDTH &&
            computeCapabilities.MaxWorkgroupInvocations >= LUDUS_GPU_PREVIEW_GROUP_WIDTH &&
            computeCapabilities.MaxStorageBindings >= LUDUS_GPU_PREVIEW_STORAGE_BINDING_COUNT)
        {
            selected = RenderGraphRenderer::HardwareRayTracing;
        }
    }
    outRenderer = selected;
    return Status::Ready;
}

struct RenderGraphActivation::State final
{
    rhi::DeviceHandle Device{};
    StaticArray<uint8, format::IDENTITY_BYTES> Interface{};
    /// Host vertex interface identity of a host that fills per-draw uniforms by name; see AdmitNamedUniforms.
    StaticArray<uint8, format::IDENTITY_BYTES> VertexInterface{};
    bool CanAdmitNamedUniforms = false;
    rhi::RasterShaderDescription CompositeVertex{};
    rhi::RasterShaderDescription CompositeFragment{};
    /// Shared by every generation under ExactPool. Declared before the generations,
    /// so their graphs return leased attachments before the pool is destroyed.
    RenderGraphAttachmentPool Pool;
    bool IsPooled = false;
    /// Shared by every generation, so active and candidate graphs share renderer-owned programs.
    /// Declared before the generations, so their graphs return program leases before it is destroyed.
    RenderGraphProgramCache ProgramCache;
    core::UniquePtr<Generation> Active;
    core::UniquePtr<Generation> Candidate;
    uint64 NextSerial = 0;
    uint32 ReferenceWidth = 0;
    uint32 ReferenceHeight = 0;
    RenderGraphActivationReport Report{};
    /// Retention every generation's graph offers its large ray scenes (SetInputRetention).
    RenderGraphInputRetention InputRetention{};
    /// One retained publication of SetExternalInput. A name occurs once per record layout.
    struct NamedExternalInput final
    {
        rhi::GpuDebugName Name{};
        RenderGraphExternalInput Publication;
        [[nodiscard]] bool IsSameLayout(const internal::ExternalInputPublication& other) const noexcept
        {
            const internal::ExternalInputPublication& own = *Publication.mPublication;
            return own.Target == other.Target && own.LayoutDigest == other.LayoutDigest && own.Stride == other.Stride &&
                   own.Capacity == other.Capacity;
        }
    };
    /// Both live generations may declare every input with a different layout.
    static constexpr usize NAMED_EXTERNAL_INPUT_COUNT = 2 * format::MAX_EXTERNAL_INPUTS;
    StaticArray<NamedExternalInput, NAMED_EXTERNAL_INPUT_COUNT> ExternalInputs{};
    RenderGraphMissingExternalInput MissingExternalInput = RenderGraphMissingExternalInput::Reject;
    /// Whether a live generation declares this entry's name with this entry's layout.
    [[nodiscard]] bool IsExternalInputUsed(const NamedExternalInput& entry) const noexcept
    {
        const internal::ExternalInputPublication& records = *entry.Publication.mPublication;
        for (const Generation* generationOrNull : {Active.Get(), Candidate.Get()})
        {
            uint32 input = 0;
            if (generationOrNull == nullptr ||
                generationOrNull->Graph.FindExternalInput(internal::GetTextView(entry.Name), input) == false)
            {
                continue;
            }
            const format::ExternalInput& declared = generationOrNull->Package->GetPlan().ExternalInputs[input];
            if (records.Stride == declared.Stride && records.Capacity == declared.Count &&
                std::memcmp(records.LayoutDigest.GetData(),
                            declared.LayoutDigests[static_cast<usize>(records.Target)],
                            format::IDENTITY_BYTES) == 0)
            {
                return true;
            }
        }
        return false;
    }
    /// Bind the retained publications to one generation. Its next Update rejects an input that stays unbound.
    /// @return Ready to continue with Update, or NotReady while a publication is validated.
    [[nodiscard]] Status BindExternalInputs(Generation& inoutGeneration) noexcept
    {
        RenderGraph& graph = inoutGeneration.Graph;
        for (uint32 input = 0; input < graph.GetExternalInputCount(); ++input)
        {
            RenderGraphExternalInputState declared;
            static_cast<void>(graph.GetExternalInputState(input, declared));
            Status bound = Status::NotReady;
            bool isOffered = false;
            for (const NamedExternalInput& entry : ExternalInputs)
            {
                const BorrowedView<const char> name = internal::GetTextView(entry.Name);
                if (entry.Publication.IsPublished() == false || bound == Status::Ready ||
                    std::string_view{name.GetDataOrNull(), name.GetSize()} !=
                        std::string_view{declared.Name.GetDataOrNull(), declared.Name.GetSize()})
                {
                    continue;
                }
                // A publication for the other generation's layout is refused here and the search goes on.
                bound = graph.SetExternalInput(input, entry.Publication, entry.Publication.GetRevision());
                isOffered = true;
                if (bound == Status::NotReady)
                {
                    return bound;
                }
            }
            // Only the candidate can read these records. The drawing generation has none of its own, so it keeps its
            // empty set. A refused scene would otherwise hold back the candidate as well.
            const bool canStayEmpty = MissingExternalInput == RenderGraphMissingExternalInput::UseEmpty &&
                                      &inoutGeneration == Active.Get() && Candidate.Get() != nullptr &&
                                      (declared.IsBound == false || declared.IsPlaceholder == true);
            if (isOffered == true && bound != Status::Ready && canStayEmpty == false)
            {
                return bound;
            }
        }
        return MissingExternalInput == RenderGraphMissingExternalInput::UseEmpty ? graph.BindEmptyExternalInputs()
                                                                                 : Status::Ready;
    }
    /// Recording path every generation adopts when it activates (SetExecution).
    RenderGraphExecution Execution = RenderGraphExecution::Direct;
    void FailCandidate(Status status, RenderGraphFailureStage stage) noexcept
    {
        Candidate.Reset();
        Report.Candidate = RenderGraphCandidateState::Failed;
        Report.LastFailure = status;
        Report.CandidateFailureStage = stage;
    }
    /// Publish the complete candidate; the replaced graph retires through RHI completion.
    void Activate() noexcept
    {
        core::UniquePtr<Generation> retired;
        retired.Swap(Active);
        Active.Swap(Candidate);
        Report.ActiveGeneration = Active->Serial;
        Report.ActiveRenderer = Report.CandidateRenderer;
        Report.Candidate = RenderGraphCandidateState::None;
        retired.Reset();
        if (Execution != RenderGraphExecution::Direct)
        {
            // A plan outside the ordered profile keeps recording Direct; its execution report says so.
            static_cast<void>(Active->Graph.SetExecution(Execution));
        }
    }
};
RenderGraphActivation::RenderGraphActivation() noexcept = default;
RenderGraphActivation::~RenderGraphActivation() noexcept
{
    Reset();
}
Status RenderGraphActivation::Initialize(rhi::DeviceHandle device,
                                         BorrowedView<const uint8> interfaceIdentity,
                                         const rhi::RasterShaderDescription& compositeVertex,
                                         const rhi::RasterShaderDescription& compositeFragment,
                                         RenderGraphAllocation allocation) noexcept
{
    if (mState.Get() != nullptr)
    {
        return Status::InvalidState;
    }
    if (interfaceIdentity.IsValid() == false || interfaceIdentity.GetSize() != format::IDENTITY_BYTES ||
        (allocation != RenderGraphAllocation::ExactPool && allocation != RenderGraphAllocation::SerialControl))
    {
        return Status::InvalidDescription;
    }
    State* allocationOrNull = new (std::nothrow) State;
    core::UniquePtr<State> candidate{allocationOrNull};
    if (candidate.Get() == nullptr)
    {
        return Status::OutOfMemory;
    }
    candidate->Device = device;
    for (usize i = 0; i < format::IDENTITY_BYTES; ++i)
    {
        candidate->Interface[i] = interfaceIdentity[i];
    }
    candidate->CompositeVertex = compositeVertex;
    candidate->CompositeFragment = compositeFragment;
    candidate->IsPooled = allocation == RenderGraphAllocation::ExactPool;
    const Status cached = candidate->ProgramCache.Initialize(device);
    if (cached != Status::Ready)
    {
        return cached;
    }
    if (candidate->IsPooled == true)
    {
        const Status bound = candidate->Pool.Initialize(device);
        if (bound != Status::Ready)
        {
            return bound;
        }
    }
    mState.Swap(candidate);
    return Status::Ready;
}
Status RenderGraphActivation::AdmitNamedUniforms(BorrowedView<const uint8> vertexIdentity) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    if (vertexIdentity.IsValid() == false || vertexIdentity.GetSize() != format::IDENTITY_BYTES)
    {
        return Status::InvalidDescription;
    }
    for (usize i = 0; i < format::IDENTITY_BYTES; ++i)
    {
        mState->VertexInterface[i] = vertexIdentity[i];
    }
    mState->CanAdmitNamedUniforms = true;
    return Status::Ready;
}
Status RenderGraphActivation::Stage(core::UniquePtr<RenderGraphPackage> package,
                                    const LightTransformerModelDescription* modelOrNull) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    return StageAtSize(core::Move(package), mState->ReferenceWidth, mState->ReferenceHeight, modelOrNull);
}
Status RenderGraphActivation::StageAtSize(core::UniquePtr<RenderGraphPackage> package,
                                          uint32 referenceWidth,
                                          uint32 referenceHeight,
                                          const LightTransformerModelDescription* modelOrNull) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    // Diagnostic and capture profile generations run only in their own RenderGraph, never as drawing output.
    if (package.Get() == nullptr || package->IsLoaded() == false || package->IsRayPathCapture() == true ||
        package->IsCaptureProfile() == true)
    {
        return Status::InvalidDescription;
    }
    // A newer request supersedes any unactivated candidate, whatever its outcome.
    state.Candidate.Reset();
    state.Report.CandidateReport = {};
    state.Report.CandidateRejection = RenderGraphSceneRejection::None;
    state.Report.CandidateFailureStage = RenderGraphFailureStage::None;
    state.Report.CandidateExternalInput = {};
    state.Report.CandidateGeneration = ++state.NextSerial;
    state.Report.CandidateRenderer =
        RequiresHardwareRayTracing(package->GetPlan()) == true
            ? RenderGraphRenderer::HardwareRayTracing
            : (UsesRayTracing(package->GetPlan()) == true ? RenderGraphRenderer::ComputeRayTracing
                                                          : RenderGraphRenderer::Raster);
    const bool isAdmittedByName =
        state.CanAdmitNamedUniforms == true &&
        AreIdentitiesEqual(package->GetVertexInterfaceIdentity(), state.VertexInterface) == true;
    if (AreIdentitiesEqual(package->GetInterfaceIdentity(), state.Interface) == false && isAdmittedByName == false)
    {
        state.Report.Candidate = RenderGraphCandidateState::RestartRequired;
        state.Report.LastFailure = Status::Unsupported;
        return Status::Unsupported;
    }
    Generation* allocationOrNull = new (std::nothrow) Generation;
    core::UniquePtr<Generation> generation{allocationOrNull};
    if (generation.Get() == nullptr)
    {
        state.FailCandidate(Status::OutOfMemory, RenderGraphFailureStage::Setup);
        return Status::OutOfMemory;
    }
    generation->Package.Swap(package);
    generation->Serial = state.Report.CandidateGeneration;
    // RenderGraphPrograms is tens of KiB: a stack temporary here, beneath the caller's frame,
    // overflowed the browser's default 64 KiB stack into the allocator's static state.
    // The new-expression constructs the returned value in place; Initialize copies what it keeps.
    RenderGraphPrograms* programsOrNull = new (std::nothrow)
        RenderGraphPrograms(generation->Package->GetPrograms(state.CompositeVertex, state.CompositeFragment, true));
    const core::UniquePtr<RenderGraphPrograms> programs{programsOrNull};
    if (programs.Get() == nullptr)
    {
        state.FailCandidate(Status::OutOfMemory, RenderGraphFailureStage::Setup);
        return Status::OutOfMemory;
    }
    const Status status = generation->Graph.Initialize(state.Device,
                                                       generation->Package->GetPlan(),
                                                       *programs,
                                                       state.IsPooled == true ? &state.Pool : nullptr,
                                                       referenceWidth,
                                                       referenceHeight,
                                                       modelOrNull,
                                                       &state.ProgramCache);
    if (IsAccepted(status) == false)
    {
        state.FailCandidate(status, RenderGraphFailureStage::Setup);
        return status;
    }
    generation->Graph.SetInputRetention(state.InputRetention);
    state.Candidate.Swap(generation);
    state.Report.Candidate = RenderGraphCandidateState::Preparing;
    return status;
}
Status RenderGraphActivation::StageSelected(core::UniquePtr<RenderGraphPackage> rasterPackage,
                                            core::UniquePtr<RenderGraphPackage> rayPackageOrNull,
                                            RenderGraphPreference preference) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    if (rasterPackage.Get() == nullptr || rasterPackage->IsLoaded() == false ||
        UsesRayTracing(rasterPackage->GetPlan()) == true ||
        (rayPackageOrNull.Get() != nullptr &&
         (rayPackageOrNull->IsLoaded() == false || UsesRayTracing(rayPackageOrNull->GetPlan()) == false)))
    {
        return Status::InvalidDescription;
    }
    RenderGraphRenderer selected;
    const Status status = SelectRenderGraphRenderer(mState->Device, preference, selected);
    if (status != Status::Ready)
    {
        return status;
    }
    if (preference == RenderGraphPreference::Automatic && rayPackageOrNull.Get() != nullptr &&
        RequiresHardwareRayTracing(rayPackageOrNull->GetPlan()) == false)
    {
        return Stage(core::Move(rayPackageOrNull));
    }
    if (selected == RenderGraphRenderer::HardwareRayTracing && rayPackageOrNull.Get() != nullptr &&
        RequiresNativeRayPipeline(rayPackageOrNull->GetPlan()) == true)
    {
        rhi::RayCapabilities capabilities;
        const Status capabilityStatus = rhi::GetRayCapabilities(mState->Device, capabilities);
        if (capabilityStatus != Status::Ready && capabilityStatus != Status::Unsupported)
        {
            return capabilityStatus;
        }
        if (capabilities.RayPipelines == false)
        {
            selected = RenderGraphRenderer::Raster;
        }
    }
    return selected == RenderGraphRenderer::HardwareRayTracing && rayPackageOrNull.Get() != nullptr
               ? Stage(core::Move(rayPackageOrNull))
               : Stage(core::Move(rasterPackage));
}
Status
RenderGraphActivation::StageBrowserConfiguration(BorrowedView<RenderGraphBrowserConfiguration> inoutConfigurations,
                                                 RenderGraphBrowserSelection& outSelection) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    RenderGraphBrowserSelection selected;
    const Status selection =
        SelectRenderGraphBrowserConfiguration(state.Device,
                                              {inoutConfigurations.GetDataOrNull(), inoutConfigurations.GetSize()},
                                              selected);
    if (selected.RequestedName.IsEmpty() == false)
    {
        outSelection = selected;
    }
    if (selection == Status::Unsupported && selected.RequestedName.IsEmpty() == false)
    {
        state.Report.CandidateReport = {};
        state.Report.CandidateRejection = RenderGraphSceneRejection::None;
        state.Report.CandidateGeneration = ++state.NextSerial;
        state.Report.IsCandidateSetupReady = false;
        state.FailCandidate(selection, RenderGraphFailureStage::CapabilityAdmission);
        return selection;
    }
    return selection == Status::Ready ? Stage(core::Move(inoutConfigurations[selected.EffectiveIndex].Package))
                                      : selection;
}
Status RenderGraphActivation::Resize(uint32 referenceWidth, uint32 referenceHeight) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    if (referenceWidth == 0 || referenceHeight == 0)
    {
        return Status::NotReady;
    }
    state.ReferenceWidth = referenceWidth;
    state.ReferenceHeight = referenceHeight;
    Status activeStatus = Status::Ready;
    if (state.Active.Get() != nullptr)
    {
        activeStatus = state.Active->Graph.Resize(referenceWidth, referenceHeight);
    }
    if (state.Candidate.Get() != nullptr)
    {
        const Status candidateStatus = state.Candidate->Graph.Resize(referenceWidth, referenceHeight);
        if (IsAccepted(candidateStatus) == false)
        {
            state.FailCandidate(candidateStatus, RenderGraphFailureStage::Resize);
            return candidateStatus;
        }
        if (candidateStatus == Status::Pending)
        {
            state.Candidate->SceneRevision = 0;
            state.Report.Candidate = RenderGraphCandidateState::NeedsUpdate;
            activeStatus = IsAccepted(activeStatus) == true ? Status::Pending : activeStatus;
        }
    }
    return activeStatus;
}
void RenderGraphActivation::SetInputRetention(const RenderGraphInputRetention& retention) noexcept
{
    if (mState.Get() == nullptr)
    {
        return;
    }
    State& state = *mState;
    state.InputRetention = retention;
    for (Generation* generationOrNull : {state.Active.Get(), state.Candidate.Get()})
    {
        if (generationOrNull != nullptr)
        {
            generationOrNull->Graph.SetInputRetention(retention);
        }
    }
}
Status RenderGraphActivation::SetExecution(RenderGraphExecution execution) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    if (execution != RenderGraphExecution::Direct && execution != RenderGraphExecution::OrderedGraph &&
        execution != RenderGraphExecution::MergedOrderedGraph)
    {
        return Status::InvalidDescription;
    }
    State& state = *mState;
    state.Execution = execution;
    if (state.Active.Get() == nullptr)
    {
        return Status::Ready;
    }
    return state.Active->Graph.SetExecution(execution);
}
RenderGraphExecution RenderGraphActivation::GetExecution() const noexcept
{
    return mState.Get() == nullptr ? RenderGraphExecution::Direct : mState->Execution;
}
Status RenderGraphActivation::SetExternalInput(BorrowedView<const char> name,
                                               const RenderGraphExternalInput& publication,
                                               uint64 expectedRevision) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    rhi::GpuDebugName stored;
    const BorrowedView<const char> trimmed = internal::TrimTerminator(name);
    if (trimmed.IsValid() == false || trimmed.IsEmpty() == true || rhi::MakeGpuDebugName(trimmed, stored) == false ||
        publication.IsPublished() == false || expectedRevision == 0 || publication.GetRevision() != expectedRevision)
    {
        return Status::InvalidDescription;
    }
    if (publication.mPublication->Device != state.Device)
    {
        return Status::InvalidHandle;
    }
    State::NamedExternalInput* selectedOrNull = nullptr;
    State::NamedExternalInput* freeOrNull = nullptr;
    State::NamedExternalInput* unusedOrNull = nullptr;
    for (State::NamedExternalInput& entry : state.ExternalInputs)
    {
        if (entry.Publication.IsPublished() == false)
        {
            freeOrNull = freeOrNull == nullptr ? &entry : freeOrNull;
        }
        else if (entry.Name.Text == stored.Text && entry.IsSameLayout(*publication.mPublication) == true)
        {
            selectedOrNull = &entry;
        }
        else if (unusedOrNull == nullptr && state.IsExternalInputUsed(entry) == false)
        {
            unusedOrNull = &entry;
        }
    }
    selectedOrNull = selectedOrNull != nullptr ? selectedOrNull : freeOrNull != nullptr ? freeOrNull : unusedOrNull;
    if (selectedOrNull == nullptr)
    {
        return Status::CapacityExceeded;
    }
    selectedOrNull->Name = stored;
    selectedOrNull->Publication = publication;
    return Status::Ready;
}
void RenderGraphActivation::ClearExternalInputs() noexcept
{
    if (mState.Get() == nullptr)
    {
        return;
    }
    mState->ExternalInputs = {};
    for (Generation* generationOrNull : {mState->Active.Get(), mState->Candidate.Get()})
    {
        if (generationOrNull != nullptr)
        {
            generationOrNull->Graph.ClearExternalInputs();
        }
    }
}
void RenderGraphActivation::SetMissingExternalInput(RenderGraphMissingExternalInput policy) noexcept
{
    if (mState.Get() != nullptr)
    {
        mState->MissingExternalInput = policy;
    }
}
Status RenderGraphActivation::Poll() noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    Status activeStatus = Status::NotReady;
    if (state.Active.Get() != nullptr)
    {
        activeStatus = state.Active->Graph.Poll();
    }
    if (state.Candidate.Get() == nullptr)
    {
        return activeStatus;
    }
    if (state.Active.Get() != nullptr && state.Active->Graph.HasUnconfirmedEncoding() == true)
    {
        return activeStatus;
    }
    Generation& candidate = *state.Candidate;
    const Status candidateStatus = candidate.Graph.Poll();
    if (IsAccepted(candidateStatus) == false && state.Active.Get() == nullptr &&
        candidate.Graph.GetLastFailureStage() == RenderGraphFailureStage::RayScene)
    {
        // A large ray scene is refused after Update accepted it, while it prepares off the caller's thread. With
        // nothing drawing, that is the refusal Update reports for a scene prepared on the caller's thread: the
        // generation stays and asks for the scene again, and its Update then reports the refusal without
        // preparing it again.
        candidate.SceneRevision = 0;
        state.Report.Candidate = RenderGraphCandidateState::NeedsUpdate;
        state.Report.CandidateReport = candidate.Graph.GetReport();
        state.Report.CandidateRejection = candidate.Graph.GetLastRejection();
        return candidateStatus;
    }
    if (IsAccepted(candidateStatus) == false)
    {
        state.FailCandidate(candidateStatus, candidate.Graph.GetLastFailureStage());
        return state.Active.Get() != nullptr ? activeStatus : candidateStatus;
    }
    if (candidateStatus == Status::Pending)
    {
        state.Report.Candidate = RenderGraphCandidateState::Preparing;
        return state.Active.Get() != nullptr ? activeStatus : candidateStatus;
    }
    candidate.IsSetupReady = true;
    const uint64 latest = state.Report.LatestSceneRevision;
    if (candidate.Graph.HasPendingResize() == true ||
        (latest != 0 && candidate.Graph.GetDrawableSceneRevision() != latest))
    {
        state.Report.Candidate = latest != 0 && candidate.SceneRevision == latest
                                     ? RenderGraphCandidateState::Preparing
                                     : RenderGraphCandidateState::NeedsUpdate;
        return state.Active.Get() != nullptr ? activeStatus : Status::Pending;
    }
    state.Activate();
    return Status::Ready;
}
Status RenderGraphActivation::Update(BorrowedView<const RenderGraphMesh> meshes,
                                     BorrowedView<const RenderGraphItem> items,
                                     BorrowedView<const ViewDescription> cameras,
                                     uint64 sceneRevision,
                                     RenderGraphCoveragePolicy policy,
                                     RenderGraphReport& outReport,
                                     const SceneShaderInputs* sceneInputsOrNull,
                                     uint64 contentRevision) noexcept
{
    const RenderGraphGenerationItems shared = { .Active = items, .Candidate = items };
    return Update(meshes, shared, cameras, sceneRevision, policy, outReport, sceneInputsOrNull, contentRevision);
}
Status RenderGraphActivation::Update(BorrowedView<const RenderGraphMesh> meshes,
                                     const RenderGraphGenerationItems& generationItems,
                                     BorrowedView<const ViewDescription> cameras,
                                     uint64 sceneRevision,
                                     RenderGraphCoveragePolicy policy,
                                     RenderGraphReport& outReport,
                                     const SceneShaderInputs* sceneInputsOrNull,
                                     uint64 contentRevision) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    const BorrowedView<const RenderGraphItem> items = generationItems.Active;
    const BorrowedView<const RenderGraphItem> candidateItems = generationItems.Candidate;
    if (items.IsValid() == false || candidateItems.IsValid() == false || items.GetSize() != candidateItems.GetSize())
    {
        return Status::InvalidDescription;
    }
    for (usize i = 0; i < items.GetSize(); ++i)
    {
        if (items[i].SourceId != candidateItems[i].SourceId)
        {
            return Status::InvalidDescription;
        }
    }
    State& state = *mState;
    Status activeStatus = Status::NotReady;
    bool isActiveAccepting = false;
    if (state.Active.Get() != nullptr)
    {
        activeStatus = state.BindExternalInputs(*state.Active);
        if (activeStatus == Status::Ready)
        {
            activeStatus = state.Active->Graph.Update(meshes,
                                                      items,
                                                      cameras,
                                                      sceneRevision,
                                                      policy,
                                                      outReport,
                                                      sceneInputsOrNull,
                                                      contentRevision);
        }
        isActiveAccepting = IsAccepted(activeStatus);
        if (isActiveAccepting == true)
        {
            state.Report.LatestSceneRevision = sceneRevision;
        }
    }
    if (state.Candidate.Get() == nullptr || state.Candidate->IsSetupReady == false)
    {
        return activeStatus;
    }
    Generation& candidate = *state.Candidate;
    const Status bound = state.BindExternalInputs(candidate);
    if (bound != Status::Ready)
    {
        state.Report.CandidateExternalInput = candidate.Graph.GetLastExternalInputRejection();
        if (bound != Status::NotReady && isActiveAccepting == true)
        {
            state.FailCandidate(bound, RenderGraphFailureStage::ExternalInputs);
        }
        return state.Active.Get() != nullptr ? activeStatus : bound;
    }
    RenderGraphReport candidateReport;
    const Status candidateStatus = candidate.Graph.Update(meshes,
                                                          candidateItems,
                                                          cameras,
                                                          sceneRevision,
                                                          policy,
                                                          candidateReport,
                                                          sceneInputsOrNull,
                                                          contentRevision);
    state.Report.CandidateExternalInput = candidate.Graph.GetLastExternalInputRejection();
    if (candidateStatus != Status::NotReady)
    {
        state.Report.CandidateReport = candidateReport;
        state.Report.CandidateRejection = candidate.Graph.GetLastRejection();
    }
    if (IsAccepted(candidateStatus) == true)
    {
        candidate.SceneRevision = sceneRevision;
        state.Report.Candidate = RenderGraphCandidateState::Preparing;
    }
    else if (isActiveAccepting == true)
    {
        // The new generation cannot cover what the drawing generation accepts.
        state.FailCandidate(candidateStatus, candidate.Graph.GetLastFailureStage());
    }
    if (state.Active.Get() != nullptr)
    {
        return activeStatus;
    }
    outReport = candidateReport;
    if (IsAccepted(candidateStatus) == true)
    {
        state.Report.LatestSceneRevision = sceneRevision;
    }
    return candidateStatus;
}
RenderGraph* RenderGraphActivation::GetActiveOrNull() noexcept
{
    return mState.Get() != nullptr && mState->Active.Get() != nullptr ? &mState->Active->Graph : nullptr;
}
WorldFeatureSupport RenderGraphActivation::GetCandidateWorldFeatureSupport(WorldFeature feature) const noexcept
{
    return mState.Get() != nullptr && mState->Candidate.Get() != nullptr && mState->Candidate->IsSetupReady == true
               ? mState->Candidate->Graph.GetWorldFeatureSupport(feature)
               : WorldFeatureSupport::NotRendered;
}
RenderGraphActivationReport RenderGraphActivation::GetReport() const noexcept
{
    if (mState.Get() == nullptr)
    {
        return {};
    }
    RenderGraphActivationReport report = mState->Report;
    const Generation* candidateOrNull = mState->Candidate.Get();
    report.IsCandidateSetupReady = candidateOrNull != nullptr && candidateOrNull->IsSetupReady == true;
    return report;
}
RenderGraphPoolReport RenderGraphActivation::GetPoolReport() const noexcept
{
    return mState.Get() != nullptr ? mState->Pool.GetReport() : RenderGraphPoolReport{};
}
RenderGraphProgramCacheReport RenderGraphActivation::GetProgramCacheReport() const noexcept
{
    return mState.Get() != nullptr ? mState->ProgramCache.GetReport() : RenderGraphProgramCacheReport{};
}
void RenderGraphActivation::TrimPool() noexcept
{
    if (mState.Get() != nullptr)
    {
        mState->Pool.Trim();
    }
}
void RenderGraphActivation::Reset() noexcept
{
    if (mState.Get() != nullptr)
    {
        mState->Candidate.Reset();
        mState->Active.Reset();
        mState->Pool.Reset();
        mState->ProgramCache.Reset();
    }
    mState.Reset();
}
} // namespace ludus::graphics::renderer
