// The measurements are the command's output, including in Release. Use the logging
// header's Info threshold in this translation unit even when the engine strips Info.
#if defined(LUDUS_COMPILED_LOG_LEVEL)
#    undef LUDUS_COMPILED_LOG_LEVEL
#endif

#include <ludus/content/procedural/character/human_family.h>

#include <ludus/content/content.h>
#include <ludus/content/procedural/core/generation_cache.h>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>

namespace
{
using namespace ludus::content;
using namespace ludus::content::procedural;
using namespace ludus::foundation::logging;

constexpr LogCategory HUMAN_LOG{"Human"};
constexpr GenerationCacheLimits CACHE_LIMITS{1, 1024};

int InspectFamily(const char* directory) noexcept
{
    Bytes manifest;
    Bytes mesh;
    if (ReadFile(directory, "family.json", MAX_HUMAN_MANIFEST_BYTES, manifest) != Status::Ok ||
        ReadFile(directory, "mesh.json", MAX_HUMAN_MESH_BYTES, mesh) != Status::Ok)
    {
        LUDUS_LOG_ERROR(HUMAN_LOG,
                        "Check {}/family.json (up to {} bytes) and mesh.json (up to {} bytes) are readable.",
                        directory,
                        MAX_HUMAN_MANIFEST_BYTES,
                        MAX_HUMAN_MESH_BYTES);
        return 1;
    }
    MemoryGenerationCacheStore store(CACHE_LIMITS);
    GenerationCoordinator coordinator(store);
    GenerationTrace trace(1);
    HumanInspection inspection;
    const GenerationStatus status = TryCookHumanFamily({manifest.Data().data(), manifest.Data().size()},
                                                       {mesh.Data().data(), mesh.Data().size()},
                                                       coordinator,
                                                       trace,
                                                       inspection);
    if (status != GenerationStatus::Success)
    {
        if (status == GenerationStatus::CapacityExceeded)
        {
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "{} exceeds an H0 limit. Check the JSON budgets and reduce the mesh to at most {} vertices "
                            "and {} triangles.",
                            directory,
                            MAX_HUMAN_VERTICES,
                            MAX_HUMAN_TRIANGLES);
        }
        else if (status == GenerationStatus::ConstraintFailed)
        {
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Check {} for mismatched SHA-256 values, a broken neck loop or swapped landmarks. Restore "
                            "the matching mesh and family revision.",
                            directory);
        }
        else if (status == GenerationStatus::OutOfMemory)
        {
            LUDUS_LOG_ERROR(HUMAN_LOG, "Free memory before inspecting {} again.", directory);
        }
        else
        {
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Invalid family in {}. Check the version-one fields, unique IDs, guide order, triangle "
                            "indices and weights against the neutral-human fixture.",
                            directory);
        }
        return 1;
    }
    const auto report = [](const char* name, ludus::foundation::math::Vector3d point) noexcept {
        LUDUS_LOG_INFO(HUMAN_LOG, "{} = ({}, {}, {}) m", name, point.X, point.Y, point.Z);
    };
    report("Crown", inspection.Crown);
    report("Sole", inspection.Sole);
    report("Left shoulder", inspection.LeftShoulder);
    report("Right shoulder", inspection.RightShoulder);
    report("Left eye", inspection.LeftEye);
    report("Right eye", inspection.RightEye);
    LUDUS_LOG_INFO(HUMAN_LOG,
                   "Stature {} m, shoulder breadth {} m, eye separation {} m",
                   inspection.Stature,
                   inspection.ShoulderBreadth,
                   inspection.EyeSeparation);
    return 0;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    LogConfig config{};
    config.EnableConsole = true;
    config.EnableFile = false;
    (void)LogSystem::Initialize(config);
    int result = 1;
    if (argumentCount == 2)
    {
        result = InspectFamily(arguments[1]);
    }
    else
    {
        LUDUS_LOG_ERROR(HUMAN_LOG, "Run ludus_inspect_human <directory containing family.json and mesh.json>.");
    }
    (void)LogSystem::Shutdown();
    return result;
}
