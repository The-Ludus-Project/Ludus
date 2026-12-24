// Manual measurement tool of the difficult-lighting target study (reference_target_study.h); not a CTest case.
//
// usage: ludus_reference_target_study SCENE OUTPUT {camera|light|regions} [NAME=VALUE ...]
//
// SCENE is a cooked scene directory (`ludus-cook pbrt ENTRY SCENE`) and OUTPUT an existing directory. Names:
//   width height depth roulette   capture settings; roulette equal to depth disables it
//   objects                       all, exposed (no dielectrics), bare (emitters and diffuse receivers) or emitters
//   emitter                       cooked, or an R,G,B Lambertian reflectance that replaces the emitters' surface
//   samples                       camera paths per pixel and batch, light particles per batch, or rays per region pixel
//   batches seed threads          batch b uses root seed `seed + b`
//
// `camera` and `light` publish batches.rgb32f (batch, row, column, RGB), pixels.f64 (nonzero count, sum, square sum
// and maximum of the luminance contributions of each pixel over every batch) and report.json. `regions` publishes
// objects.u32, the object that every primary ray of a pixel reaches. Values are little-endian on every supported host.
#include "reference_target_study.h"

#include <ludus/content/content.h>
#include <ludus/foundation/base/parse_number.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/persistence.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/time/time.hpp>

#include <cstdio>
#include <cstring>
#include <span>
#include <string_view>

namespace
{
using namespace ludus::foundation;
namespace resources = ludus::resources;
namespace rhi = ludus::graphics::rhi;
namespace study = ludus::graphics::renderer::testing;

constexpr usize SCENE_BYTES = usize{384} * 1024 * 1024;
constexpr usize REPORT_BYTES = usize{4} * 1024 * 1024;
constexpr usize CHANNELS = 3;
constexpr int SCENE_ARGUMENT = 1;
constexpr int OUTPUT_ARGUMENT = 2;
constexpr int STRATEGY_ARGUMENT = 3;
constexpr int FIRST_OPTION = 4;
constexpr uint32 MAX_EXTENT = 1024;
constexpr uint32 MAX_DEPTH = 64;
constexpr uint32 MAX_BATCHES = 1024;
constexpr uint32 MAX_THREADS = 64;
constexpr uint32 MAX_CAMERA_SAMPLES = 1u << 20;
constexpr uint32 DEFAULT_WIDTH = 128;
constexpr uint32 DEFAULT_HEIGHT = 96;
constexpr uint32 DEFAULT_DEPTH = 8;
constexpr uint32 DEFAULT_ROULETTE = 3;
constexpr uint32 DEFAULT_SAMPLES = 16;
constexpr float64 NANOSECONDS_TO_SECONDS = 1e-9;

struct ObjectName final
{
    std::string_view Name;
    study::StudyObjects Objects = study::StudyObjects::All;
};
constexpr ObjectName OBJECT_NAMES[]{
    {"all", study::StudyObjects::All},
    {"exposed", study::StudyObjects::WithoutDielectrics},
    {"bare", study::StudyObjects::EmittersAndReceivers},
    {"emitters", study::StudyObjects::EmittersOnly},
};
constexpr std::string_view LOSS_NAMES[]{
    "diffuse",
    "conductor",
    "dielectric",
    "geometric_side",
    "shading_normal",
    "depth_limit",
    "invalid",
};
static_assert(sizeof(LOSS_NAMES) / sizeof(LOSS_NAMES[0]) == static_cast<usize>(study::StudyFluxLoss::Count));

struct Options final
{
    study::StudySettings Settings
    {
        .Width = DEFAULT_WIDTH,
        .Height = DEFAULT_HEIGHT,
        .MaxDepth = DEFAULT_DEPTH,
        .RouletteDepth = DEFAULT_ROULETTE,
    };
    std::string_view ObjectsName = "all";
    std::string_view EmitterName = "cooked";
    uint64 Samples = DEFAULT_SAMPLES;
    uint64 Batches = 1;
    uint64 Seed = 1;
    uint64 Threads = 1;
};

[[nodiscard]] bool ParseBounded(std::string_view text, uint64 maximum, uint64& outValue) noexcept
{
    uint64 value = 0;
    if (ParseUint64(text.data(), text.size(), value) != NumberParseStatus::Success || value > maximum)
    {
        return false;
    }
    outValue = value;
    return true;
}
[[nodiscard]] bool ParseBounded(std::string_view text, uint32 maximum, uint32& outValue) noexcept
{
    uint64 value = 0;
    if (ParseBounded(text, uint64{maximum}, value) == false || value == 0)
    {
        return false;
    }
    outValue = static_cast<uint32>(value);
    return true;
}
/// Parse "R,G,B" with every channel in [0, 1].
[[nodiscard]] bool ParseReflectance(std::string_view text, math::Vector3& outReflectance) noexcept
{
    StaticArray<float32, CHANNELS> channels{};
    for (usize channel = 0; channel < CHANNELS; ++channel)
    {
        const usize separator = channel + 1 < CHANNELS ? text.find(',') : text.size();
        if (separator == std::string_view::npos)
        {
            return false;
        }
        const std::string_view field = text.substr(0, separator);
        if (ParseFloat32(field.data(), field.size(), channels[channel]) != NumberParseStatus::Success ||
            channels[channel] < 0 || channels[channel] > 1)
        {
            return false;
        }
        text.remove_prefix(channel + 1 < CHANNELS ? separator + 1 : separator);
    }
    outReflectance = {channels[0], channels[1], channels[2]};
    return true;
}
[[nodiscard]] bool ParseOption(std::string_view option, Options& inoutOptions) noexcept
{
    const usize separator = option.find('=');
    if (separator == std::string_view::npos)
    {
        return false;
    }
    const std::string_view name = option.substr(0, separator);
    const std::string_view value = option.substr(separator + 1);
    if (name == "width")
    {
        return ParseBounded(value, MAX_EXTENT, inoutOptions.Settings.Width);
    }
    if (name == "height")
    {
        return ParseBounded(value, MAX_EXTENT, inoutOptions.Settings.Height);
    }
    if (name == "depth")
    {
        return ParseBounded(value, MAX_DEPTH, inoutOptions.Settings.MaxDepth);
    }
    if (name == "roulette")
    {
        return ParseBounded(value, MAX_DEPTH, inoutOptions.Settings.RouletteDepth);
    }
    if (name == "samples")
    {
        return ParseBounded(value, ~uint64{0}, inoutOptions.Samples) == true && inoutOptions.Samples != 0;
    }
    if (name == "batches")
    {
        return ParseBounded(value, uint64{MAX_BATCHES}, inoutOptions.Batches) == true && inoutOptions.Batches != 0;
    }
    if (name == "threads")
    {
        return ParseBounded(value, uint64{MAX_THREADS}, inoutOptions.Threads) == true && inoutOptions.Threads != 0;
    }
    if (name == "seed")
    {
        return ParseBounded(value, ~uint64{0} - MAX_BATCHES, inoutOptions.Seed);
    }
    if (name == "emitter")
    {
        inoutOptions.EmitterName = value;
        inoutOptions.Settings.HasEmitterReflectance = value != "cooked";
        return value == "cooked" || ParseReflectance(value, inoutOptions.Settings.EmitterReflectance) == true;
    }
    if (name == "objects")
    {
        for (const ObjectName& candidate : OBJECT_NAMES)
        {
            if (candidate.Name == value)
            {
                inoutOptions.Settings.Objects = candidate.Objects;
                inoutOptions.ObjectsName = candidate.Name;
                return true;
            }
        }
    }
    return false;
}
[[nodiscard]] bool
PublishFile(filesystem::WriteDirectory& inoutDirectory, std::string_view name, std::span<const uint8> bytes) noexcept
{
    filesystem::WriteOptions options;
    options.MaxBytes = bytes.size();
    return inoutDirectory.Publish(name, {bytes.data(), bytes.size()}, options).Outcome.Succeeded();
}
template <typename Element>
[[nodiscard]] std::span<const uint8> ViewBytes(const Array<Element>& values) noexcept
{
    return {reinterpret_cast<const uint8*>(values.GetData()), values.GetSize() * sizeof(Element)};
}

/// Compact canonical writer of the report's objects: a key per value and commas between members.
class ReportWriter final
{
public:
    explicit ReportWriter(std::span<uint8> output) noexcept : mWriter(output) {}
    void BeginObject(std::string_view key = {}) noexcept
    {
        begin(key, false);
    }
    void BeginArray(std::string_view key) noexcept
    {
        begin(key, true);
    }
    void EndObject() noexcept
    {
        end("}");
    }
    void EndArray() noexcept
    {
        end("]");
    }
    void WriteInteger(std::string_view key, uint64 value) noexcept
    {
        beginValue(key);
        mWriter.Integer(value);
    }
    void WriteNumber(std::string_view key, float64 value) noexcept
    {
        beginValue(key);
        mWriter.Number(value);
    }
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a JSON member's key precedes its value.
    void WriteText(std::string_view key, std::string_view value) noexcept
    {
        beginValue(key);
        mWriter.String(value);
    }
    void WriteVector(std::string_view key, math::Vector3d value) noexcept
    {
        BeginArray(key);
        WriteNumber({}, value.X);
        WriteNumber({}, value.Y);
        WriteNumber({}, value.Z);
        EndArray();
    }
    void WriteVector(std::string_view key, math::Vector3 value) noexcept
    {
        const math::Vector3d wide{static_cast<float64>(value.X),
                                  static_cast<float64>(value.Y),
                                  static_cast<float64>(value.Z)};
        WriteVector(key, wide);
    }
    [[nodiscard]] parsing::ParseStatus Finish(std::span<const uint8>& outText) noexcept
    {
        return mWriter.Finish(outText);
    }

private:
    void beginValue(std::string_view key) noexcept
    {
        if (mHasPrevious == true)
        {
            mWriter.Raw(",");
        }
        mHasPrevious = true;
        if (key.empty() == false)
        {
            mWriter.String(key);
            mWriter.Raw(":");
        }
    }
    void begin(std::string_view key, bool isArray) noexcept
    {
        beginValue(key);
        mWriter.Raw(isArray == true ? "[" : "{");
        mHasPrevious = false;
    }
    void end(std::string_view bracket) noexcept
    {
        mWriter.Raw(bracket);
        mHasPrevious = true;
    }
    parsing::JsonWriter mWriter;
    bool mHasPrevious = false;
};

void WriteSettings(const Options& options, std::string_view strategy, ReportWriter& inoutReport) noexcept
{
    inoutReport.BeginObject("settings");
    inoutReport.WriteText("strategy", strategy);
    inoutReport.WriteText("objects", options.ObjectsName);
    inoutReport.WriteText("emitter", options.EmitterName);
    inoutReport.WriteInteger("width", options.Settings.Width);
    inoutReport.WriteInteger("height", options.Settings.Height);
    inoutReport.WriteInteger("depth", options.Settings.MaxDepth);
    inoutReport.WriteInteger("roulette", options.Settings.RouletteDepth);
    inoutReport.WriteInteger("samples", options.Samples);
    inoutReport.WriteInteger("batches", options.Batches);
    inoutReport.WriteInteger("seed", options.Seed);
    inoutReport.WriteInteger("threads", options.Threads);
    inoutReport.EndObject();
}
void WriteScene(const resources::SceneDefinition& source,
                const study::StudyScene& scene,
                ReportWriter& inoutReport) noexcept
{
    const ludus::graphics::renderer::internal::ReferenceSceneData& data = scene.GetJob().Scene;
    inoutReport.BeginObject("scene");
    inoutReport.WriteInteger("triangles", data.Triangles.GetSize());
    inoutReport.WriteInteger("emissive_triangles", data.Emitters.GetSize());
    inoutReport.WriteVector("launch_power", scene.GetLaunchPower());
    inoutReport.WriteVector("eye", source.Eye);
    inoutReport.WriteVector("target", source.Target);
    inoutReport.WriteNumber("vertical_fov", static_cast<float64>(source.VerticalFov));
    inoutReport.BeginArray("instances");
    for (usize index = 0; index < data.InstanceCount; ++index)
    {
        const ludus::graphics::renderer::internal::ReferenceInstance& instance = data.Instances[index];
        const ludus::graphics::renderer::ReferenceBsdf& bsdf = instance.Surface->Bsdf;
        inoutReport.BeginObject();
        inoutReport.WriteInteger("object", scene.GetSourceObject(index));
        inoutReport.WriteInteger("model", static_cast<uint64>(bsdf.Scattering.Model));
        inoutReport.WriteInteger("triangles", instance.TriangleCount);
        inoutReport.WriteNumber("eta", static_cast<float64>(bsdf.Scattering.Eta[0]));
        inoutReport.WriteNumber("alpha", static_cast<float64>(bsdf.Scattering.AlphaU));
        // The importer stores untextured reflectance in a solid swatch, so report the product RT1 shades with.
        const math::Vector4 texel = ludus::graphics::renderer::internal::SampleReferenceTexture(instance, {});
        inoutReport.WriteVector("reflectance", math::Hadamard({texel.X, texel.Y, texel.Z}, bsdf.BaseColor));
        inoutReport.WriteNumber("metallic", static_cast<float64>(bsdf.Metallic));
        inoutReport.WriteNumber("roughness", static_cast<float64>(bsdf.Roughness));
        inoutReport.WriteVector("emission", instance.Surface->Emission);
        inoutReport.EndObject();
    }
    inoutReport.EndArray();
    inoutReport.EndObject();
}
void WriteFlux(const study::StudyFlux& flux, ReportWriter& inoutReport) noexcept
{
    inoutReport.BeginObject("flux");
    inoutReport.WriteVector("launched", flux.Launched);
    inoutReport.WriteVector("escaped", flux.Escaped);
    inoutReport.WriteVector("unbalanced_escape", flux.UnbalancedEscape);
    for (usize loss = 0; loss < flux.Losses.GetSize(); ++loss)
    {
        inoutReport.WriteVector(LOSS_NAMES[loss], flux.Losses[loss]);
    }
    inoutReport.WriteNumber("largest_escape_share", flux.LargestEscapeShare);
    inoutReport.WriteInteger("splats", flux.SplatCount);
    inoutReport.BeginArray("escape_bins");
    for (const float64 bin : flux.EscapeBins)
    {
        inoutReport.WriteNumber({}, bin);
    }
    inoutReport.EndArray();
    inoutReport.BeginArray("arrivals");
    for (const float64 arrival : flux.Arrivals)
    {
        inoutReport.WriteNumber({}, arrival);
    }
    inoutReport.EndArray();
    inoutReport.BeginArray("first_diffuse_arrivals");
    for (const float64 arrival : flux.FirstDiffuseArrivals)
    {
        inoutReport.WriteNumber({}, arrival);
    }
    inoutReport.EndArray();
    inoutReport.EndObject();
}
void WriteCounts(const study::StudyCameraCounts& counts, ReportWriter& inoutReport) noexcept
{
    inoutReport.BeginObject("paths");
    inoutReport.WriteInteger("traced", counts.Paths);
    inoutReport.WriteInteger("nonzero", counts.NonzeroPaths);
    inoutReport.WriteInteger("roulette_terminations", counts.RouletteTerminations);
    inoutReport.WriteInteger("closest_queries", counts.ClosestQueries);
    inoutReport.WriteInteger("visibility_queries", counts.VisibilityQueries);
    inoutReport.EndObject();
}
[[nodiscard]] bool AddBatchImage(const study::StudyBatchImage& image, Array<float32>& inoutImages) noexcept
{
    for (const math::Vector3d& pixel : image.Pixels)
    {
        if (inoutImages.TryAdd(static_cast<float32>(pixel.X)) == false ||
            inoutImages.TryAdd(static_cast<float32>(pixel.Y)) == false ||
            inoutImages.TryAdd(static_cast<float32>(pixel.Z)) == false)
        {
            return false;
        }
    }
    return true;
}
/// Trace every batch and add its image, timing and counts; false reports a failed batch.
[[nodiscard]] bool TraceBatches(const Options& options,
                                bool isLight,
                                study::StudyScene& inoutScene,
                                Array<float32>& inoutImages,
                                Array<study::StudyPixelStatistics>& inoutStatistics,
                                ReportWriter& inoutReport) noexcept
{
    inoutReport.BeginArray("batches");
    for (uint64 batch = 0; batch < options.Batches; ++batch)
    {
        study::StudyBatchImage image;
        study::StudyCameraCounts counts;
        study::StudyFlux flux;
        if (inoutScene.SetSeed(options.Seed + batch) != rhi::RasterStatus::Ready)
        {
            return false;
        }
        const uint32 threads = static_cast<uint32>(options.Threads);
        const uint64 started = time::NowTicks();
        const bool isTraced =
            isLight == true
                ? study::TraceLightBatch(inoutScene, options.Samples, threads, image, inoutStatistics.AsView(), flux)
                : study::TraceCameraBatch(inoutScene,
                                          static_cast<uint32>(options.Samples),
                                          threads,
                                          image,
                                          inoutStatistics.AsView(),
                                          counts);
        const float64 seconds = static_cast<float64>(time::NowTicks() - started) * NANOSECONDS_TO_SECONDS;
        if (isTraced == false || AddBatchImage(image, inoutImages) == false)
        {
            return false;
        }
        inoutReport.BeginObject();
        inoutReport.WriteInteger("seed", options.Seed + batch);
        inoutReport.WriteNumber("seconds", seconds);
        if (isLight == true)
        {
            WriteFlux(flux, inoutReport);
        }
        else
        {
            WriteCounts(counts, inoutReport);
        }
        inoutReport.EndObject();
        const uint64 completed = batch + 1;
        std::printf("batch %llu of %llu: %.3f s\n",
                    static_cast<unsigned long long>(completed),
                    static_cast<unsigned long long>(options.Batches),
                    seconds);
        std::fflush(stdout);
    }
    inoutReport.EndArray();
    return true;
}
} // namespace

int main(int argc, char** argv)
{
    Options options;
    const std::string_view strategy = argc > STRATEGY_ARGUMENT ? argv[STRATEGY_ARGUMENT] : "";
    bool isValid = strategy == "camera" || strategy == "light" || strategy == "regions";
    for (int index = FIRST_OPTION; index < argc && isValid == true; ++index)
    {
        isValid = ParseOption(argv[index], options);
    }
    if (isValid == false || (strategy != "light" && options.Samples > MAX_CAMERA_SAMPLES))
    {
        std::fprintf(stderr,
                     "usage: ludus_reference_target_study SCENE OUTPUT {camera|light|regions} "
                     "[width|height|depth|roulette|objects|emitter|samples|batches|seed|threads=VALUE ...]\n");
        return 1;
    }
    ludus::content::Bytes bundle;
    resources::SceneDefinition source;
    if (ludus::content::ReadFile(argv[SCENE_ARGUMENT], "scene.luscn", SCENE_BYTES, bundle) !=
            ludus::content::Status::Ok ||
        resources::SceneDefinition::Decode(bundle.Data().data(), bundle.Data().size(), source) != resources::Status::Ok)
    {
        std::fprintf(stderr, "could not read %s/scene.luscn\n", argv[SCENE_ARGUMENT]);
        return 2;
    }
    filesystem::WriteDirectory directory;
    if (directory.Open(argv[OUTPUT_ARGUMENT]).Succeeded() == false)
    {
        std::fprintf(stderr, "could not open the output directory %s\n", argv[OUTPUT_ARGUMENT]);
        return 2;
    }
    study::StudyScene scene;
    const rhi::RasterStatus built = scene.Build(source, options.Settings);
    if (built != rhi::RasterStatus::Ready)
    {
        std::fprintf(stderr, "the study cannot measure this scene: status %u\n", static_cast<uint32>(built));
        return 3;
    }
    const usize pixels = usize(options.Settings.Width) * options.Settings.Height;
    if (strategy == "regions")
    {
        Array<uint32> objects;
        const bool isOk = study::ClassifyPixels(scene, static_cast<uint32>(options.Samples), objects) == true &&
                          PublishFile(directory, "objects.u32", ViewBytes(objects)) == true;
        std::printf("%s\n", isOk == true ? "regions published" : "regions failed");
        return isOk == true ? 0 : 4;
    }
    Array<uint8> reportStorage;
    Array<float32> images;
    Array<study::StudyPixelStatistics> statistics;
    if (reportStorage.TryResize(REPORT_BYTES) == false || statistics.TryResize(pixels) == false ||
        images.TryEnsureCapacity(pixels * CHANNELS * static_cast<usize>(options.Batches)) == false)
    {
        return 4;
    }
    ReportWriter report({reportStorage.GetData(), reportStorage.GetSize()});
    report.BeginObject();
    report.WriteInteger("schema", 1);
    WriteSettings(options, strategy, report);
    WriteScene(source, scene, report);
    if (TraceBatches(options, strategy == "light", scene, images, statistics, report) == false)
    {
        std::fprintf(stderr, "a batch failed\n");
        return 4;
    }
    report.EndObject();
    std::span<const uint8> text;
    if (report.Finish(text) != parsing::ParseStatus::Ok || PublishFile(directory, "report.json", text) == false ||
        PublishFile(directory, "batches.rgb32f", ViewBytes(images)) == false ||
        PublishFile(directory, "pixels.f64", ViewBytes(statistics)) == false)
    {
        std::fprintf(stderr, "could not publish the measurement\n");
        return 4;
    }
    return 0;
}
