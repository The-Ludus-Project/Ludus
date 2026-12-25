// The assignments are the command's output, including in Release. Use the logging
// header's Info threshold in this translation unit even when the engine strips Info.
#if defined(LUDUS_COMPILED_LOG_LEVEL)
#    undef LUDUS_COMPILED_LOG_LEVEL
#endif

#include "human_export.h"

#include <ludus/content/content.h>
#include <ludus/content/procedural/character/human_appearance.h>
#include <ludus/content/procedural/character/human_face.h>
#include <ludus/content/procedural/core/generation_cache.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>

#include <string_view>

namespace
{
using namespace ludus::content;
using namespace ludus::content::procedural;
using namespace ludus::foundation::logging;
using ludus::foundation::Array;
using ludus::foundation::BorrowedView;
using ludus::foundation::StaticArray;

constexpr LogCategory HUMAN_LOG{"Human"};
constexpr GenerationCacheLimits FACE_CACHE_LIMITS{4, usize{1} << 20U};
constexpr GenerationCacheLimits APPEARANCE_CACHE_LIMITS{8, usize{8} << 20U};
constexpr usize TRACE_CAPACITY = 8;
constexpr usize MAX_LICENSE_BYTES = usize{16} * 1024;
/// Program name, fixture directory, face recipe, appearance recipe and output directory, then an optional pose.
constexpr int EXPORT_ARGUMENT_COUNT = 5;
constexpr int POSE_ARGUMENT_COUNT = 7;
constexpr int DIRECTORY_ARGUMENT = 1;
constexpr int FACE_ARGUMENT = 2;
constexpr int APPEARANCE_ARGUMENT = 3;
constexpr int OUTPUT_ARGUMENT = 4;
constexpr int POSE_OPTION_ARGUMENT = 5;
constexpr int POSE_ARGUMENT = 6;
constexpr std::string_view POSE_OPTION = "--pose";
constexpr int EXIT_FAILED = 1;
constexpr int EXIT_USAGE = 2;

BorrowedView<const uint8> Borrow(const Bytes& bytes) noexcept
{
    return {bytes.Data().data(), bytes.Data().size()};
}

/// Command-line paths.
struct ExportRequest final
{
    const char* Directory = "";
    const char* Face = "";
    const char* Appearance = "";
    const char* Output = "";
    /// Transient pose recipe; empty exports the face at rest.
    const char* Pose = "";
};

/// Every document the export reads.
struct ExportInputs final
{
    Bytes Family;
    Bytes Mesh;
    Bytes Face;
    Bytes Targets;
    Bytes FaceRecipe;
    Bytes Surface;
    Bytes SurfaceMesh;
    Bytes Appearance;
    Bytes Pose;
    Bytes License;
    Array<ResourcePath> MapFiles;
    Array<Bytes> MapBytes;
    Array<HumanMapInput> Maps;
};

bool TryLoad(const char* directory, std::string_view path, usize limit, Bytes& outBytes) noexcept
{
    if (ReadFile(directory, path, limit, outBytes) == Status::Ok)
    {
        return true;
    }
    LUDUS_LOG_ERROR(HUMAN_LOG,
                    "Could not read {}/{}. Give a path relative to {} to a regular file of up to {} bytes.",
                    directory,
                    path,
                    directory,
                    limit);
    return false;
}

const char* GetDocumentName(HumanAppearanceDocument document) noexcept
{
    switch (document)
    {
        case HumanAppearanceDocument::Face:
            return "the face inputs";
        case HumanAppearanceDocument::Surface:
            return "surface.json";
        case HumanAppearanceDocument::SurfaceMesh:
            return "surface-mesh.json";
        case HumanAppearanceDocument::Map:
            return "the map";
        case HumanAppearanceDocument::Recipe:
            return "the appearance recipe";
        default:
            return "the inputs";
    }
}

/// Print the recipe edit that removes the failure, if there is one.
void ReportRepair(const HumanAppearanceReport& report) noexcept
{
    if (report.HasRepair == true)
    {
        LUDUS_LOG_ERROR(HUMAN_LOG,
                        "Until then, set skin.details.{} to {} in the appearance recipe to export without it.",
                        report.RepairChoice.View(),
                        report.RepairValue);
    }
}

void ReportMapFailure(const HumanAppearanceReport& report) noexcept
{
    const std::string_view map = report.Map.View();
    const std::string_view file = report.File.View();
    const std::string_view slot = GetHumanSlotName(report.Slot);
    switch (report.Issue)
    {
        case HumanAppearanceIssue::MissingMap:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "The {} slot needs map '{}', but {} is missing. Restore the file, or run "
                            "generate_surfaces.py.",
                            slot,
                            map,
                            file);
            break;
        case HumanAppearanceIssue::ChangedMap:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "{} changed after surface.json recorded map '{}'. Restore the file, or record its new "
                            "SHA-256 after checking the {} slot.",
                            file,
                            map,
                            slot);
            break;
        case HumanAppearanceIssue::WrongUvRevision:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "{} was painted for UV revision '{}', but the {} slot uses '{}'. Repaint map '{}' on the "
                            "current layout and update its uvRevision.",
                            file,
                            report.FoundUvRevision.View(),
                            slot,
                            report.ExpectedUvRevision.View(),
                            map);
            break;
        case HumanAppearanceIssue::WrongEncoding:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Map '{}' has the wrong encoding or channel count for the {} slot. Use three sRGB channels "
                            "for irises, three linear channels for normals and one linear channel for masks and "
                            "roughness.",
                            map,
                            slot);
            break;
        default:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "{} is not a valid map '{}'. Save it as a square 8-bit binary PGM or PPM with the size "
                            "surface.json declares.",
                            file,
                            map);
            break;
    }
    ReportRepair(report);
}

void ReportSurfaceFailure(const HumanAppearanceReport& report) noexcept
{
    switch (report.Issue)
    {
        case HumanAppearanceIssue::MirroredUv:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Skin triangle {} is mirrored or collapsed in UV space. Unwrap it with positive area.",
                            report.Element);
            break;
        case HumanAppearanceIssue::OverlappingUv:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Skin triangles {} and {} overlap in UV space. Move one of them to free atlas space.",
                            report.Element,
                            report.OtherElement);
            break;
        case HumanAppearanceIssue::UvScale:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Skin triangle {} spans {} m per UV unit against the limit {}. Rescale its island.",
                            report.Element,
                            report.Value,
                            report.Limit);
            break;
        case HumanAppearanceIssue::UvSeam:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Map '{}' changes by {} across the UV seam between vertices {} and {}, above the limit "
                            "{}. Paint the same value on both sides of the seam.",
                            report.Map.View(),
                            report.Value,
                            report.Element,
                            report.OtherElement,
                            report.Limit);
            break;
        default:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Skin triangle {} turned to alignment {} against the limit {}. Use a less extreme face.",
                            report.Element,
                            report.Value,
                            report.Limit);
            break;
    }
    ReportRepair(report);
}

void ReportRecipeFailure(const HumanAppearanceReport& report) noexcept
{
    const std::string_view choice = report.Choice.View();
    const std::string_view repair = report.RepairChoice.View();
    if (report.Issue == HumanAppearanceIssue::StrengthOutOfRange)
    {
        LUDUS_LOG_ERROR(HUMAN_LOG,
                        "Detail '{}' has strength {}. Set it to {}, the nearest supported value.",
                        choice,
                        report.Value,
                        report.RepairValue);
    }
    else if (repair.empty() == true)
    {
        LUDUS_LOG_ERROR(HUMAN_LOG,
                        "Detail '{}' is not in surface.json. Remove it or use an ID from detailOrder.",
                        choice);
    }
    else
    {
        LUDUS_LOG_ERROR(HUMAN_LOG,
                        "'{}' is not a {} choice in surface.json. Use '{}' or another declared ID.",
                        choice,
                        GetHumanSlotName(report.Slot),
                        repair);
    }
}

void ReportFailure(GenerationStatus status, const HumanAppearanceReport& report, const ExportRequest& request) noexcept
{
    switch (report.Issue)
    {
        case HumanAppearanceIssue::None:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "The appearance cook stopped in {} (status {}). Check the input budgets and free memory, "
                            "then retry.",
                            GetDocumentName(report.Document),
                            static_cast<uint32>(status));
            break;
        case HumanAppearanceIssue::InvalidFace:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "The face is not accepted. Run: ludus_inspect_human {} --face {} {}",
                            request.Directory,
                            request.Face,
                            request.Pose);
            break;
        case HumanAppearanceIssue::InvalidDocument:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Invalid {}. Check its version-one fields, IDs and ranges against the neutral-human "
                            "fixture.",
                            GetDocumentName(report.Document));
            break;
        case HumanAppearanceIssue::StaleSurface:
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "{} was authored for another family, face or layout. Run generate_surfaces.py to rebuild "
                            "it for the current topology.",
                            GetDocumentName(report.Document));
            break;
        case HumanAppearanceIssue::UnknownChoice:
        case HumanAppearanceIssue::StrengthOutOfRange:
            ReportRecipeFailure(report);
            break;
        case HumanAppearanceIssue::MissingMap:
        case HumanAppearanceIssue::ChangedMap:
        case HumanAppearanceIssue::WrongUvRevision:
        case HumanAppearanceIssue::WrongEncoding:
        case HumanAppearanceIssue::InvalidMap:
            ReportMapFailure(report);
            break;
        default:
            ReportSurfaceFailure(report);
            break;
    }
    LUDUS_LOG_ERROR(HUMAN_LOG, "{} was not changed.", request.Output);
}

/// Load every declared map that exists; the cook reports a missing one only when the recipe uses it.
bool TryLoadMaps(const ExportRequest& request, ExportInputs& inoutInputs) noexcept
{
    HumanAppearanceReport report;
    const GenerationStatus status = TryListHumanMaps(Borrow(inoutInputs.Surface), inoutInputs.MapFiles, report);
    if (status != GenerationStatus::Success)
    {
        ReportFailure(status, report, request);
        return false;
    }
    if (inoutInputs.MapBytes.TryResize(inoutInputs.MapFiles.GetSize()) == false)
    {
        LUDUS_LOG_ERROR(HUMAN_LOG, "Free memory before loading the maps again.");
        return false;
    }
    for (usize i = 0; i < inoutInputs.MapFiles.GetSize(); ++i)
    {
        const std::string_view file = inoutInputs.MapFiles[i].View();
        const Status read = ReadFile(request.Directory, file, MAX_HUMAN_MAP_BYTES, inoutInputs.MapBytes[i]);
        if (read == Status::NotFound)
        {
            continue;
        }
        if (read != Status::Ok || inoutInputs.Maps.TryAdd({file, Borrow(inoutInputs.MapBytes[i])}) == false)
        {
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Could not read {}/{}. Check that it is a regular file of up to {} bytes.",
                            request.Directory,
                            file,
                            MAX_HUMAN_MAP_BYTES);
            return false;
        }
    }
    return true;
}

bool TryLoadInputs(const ExportRequest& request, ExportInputs& outInputs) noexcept
{
    const char* directory = request.Directory;
    return TryLoad(directory, "family.json", MAX_HUMAN_MANIFEST_BYTES, outInputs.Family) == true &&
           TryLoad(directory, "mesh.json", MAX_HUMAN_MESH_BYTES, outInputs.Mesh) == true &&
           TryLoad(directory, "face.json", MAX_HUMAN_FACE_BYTES, outInputs.Face) == true &&
           TryLoad(directory, "face-targets.json", MAX_HUMAN_FACE_TARGETS_BYTES, outInputs.Targets) == true &&
           TryLoad(directory, request.Face, MAX_HUMAN_FACE_RECIPE_BYTES, outInputs.FaceRecipe) == true &&
           TryLoad(directory, "surface.json", MAX_HUMAN_SURFACE_BYTES, outInputs.Surface) == true &&
           TryLoad(directory, "surface-mesh.json", MAX_HUMAN_SURFACE_MESH_BYTES, outInputs.SurfaceMesh) == true &&
           TryLoad(directory, request.Appearance, MAX_HUMAN_APPEARANCE_BYTES, outInputs.Appearance) == true &&
           TryLoad(directory, HUMAN_EXPORT_LICENSE, MAX_LICENSE_BYTES, outInputs.License) == true &&
           (*request.Pose == '\0' ||
            TryLoad(directory, request.Pose, MAX_HUMAN_FACE_POSE_BYTES, outInputs.Pose) == true) &&
           TryLoadMaps(request, outInputs) == true;
}

/// Create a file or replace the one an earlier export wrote.
bool TryWriteOutput(const char* directory, std::string_view path, const Bytes& bytes) noexcept
{
    Bytes existing;
    const Status read = ReadFile(directory, path, MAX_SAVE_BYTES, existing);
    const Digest digest = Hash(existing.Data());
    const bool isPresent = read == Status::Ok;
    if ((isPresent == false && read != Status::NotFound) ||
        SaveFile(directory, path, bytes.Data(), isPresent == true ? &digest : nullptr) != Status::Ok)
    {
        LUDUS_LOG_ERROR(HUMAN_LOG,
                        "Could not write {}/{}. Create the output directory, check that it is writable and that no "
                        "other program holds the file, then export again.",
                        directory,
                        path);
        return false;
    }
    return true;
}

/// Encode everything before writing anything; the glTF is written last because it names the other files.
bool TryWriteExport(const ExportRequest& request,
                    const ExportInputs& inputs,
                    const GenerationManifest& accepted,
                    const HumanAppearance& appearance,
                    const StaticArray<HumanSlotMesh, HUMAN_SLOT_COUNT>& meshes) noexcept
{
    StaticArray<Bytes, HUMAN_TEXTURE_COUNT> textures;
    Bytes buffer;
    Bytes scene;
    Bytes record;
    bool isEncoded = TryPackHumanBuffer(meshes, buffer) == true &&
                     TryWriteHumanScene(appearance, meshes, scene) == true &&
                     TryWriteHumanRecord(appearance, record) == true;
    for (usize i = 0; i < HUMAN_TEXTURE_COUNT; ++i)
    {
        HumanTextureImage image;
        isEncoded = isEncoded == true && TryReadHumanTexture(accepted, static_cast<HumanTexture>(i), image) == true &&
                    TryEncodeHumanTexture(image, textures[i]) == true;
    }
    if (isEncoded == false)
    {
        LUDUS_LOG_ERROR(HUMAN_LOG, "Could not encode the export. Free memory, then retry.");
        return false;
    }
    for (usize i = 0; i < HUMAN_TEXTURE_COUNT; ++i)
    {
        if (TryWriteOutput(request.Output, GetHumanTextureFile(static_cast<HumanTexture>(i)), textures[i]) == false)
        {
            return false;
        }
    }
    return TryWriteOutput(request.Output, HUMAN_EXPORT_LICENSE, inputs.License) == true &&
           TryWriteOutput(request.Output, HUMAN_EXPORT_BUFFER, buffer) == true &&
           TryWriteOutput(request.Output, HUMAN_EXPORT_RECORD, record) == true &&
           TryWriteOutput(request.Output, HUMAN_EXPORT_SCENE, scene) == true;
}

void PrintAppearance(const HumanAppearance& appearance) noexcept
{
    for (usize i = 0; i < HUMAN_SLOT_COUNT; ++i)
    {
        const HumanSlotAssignment& slot = appearance.Slots[i];
        LUDUS_LOG_INFO(HUMAN_LOG,
                       "{}: {}, {} vertices, {} triangles",
                       GetHumanSlotName(static_cast<HumanSlot>(i)),
                       slot.Choice.View(),
                       slot.VertexCount,
                       slot.TriangleCount);
    }
    const HumanAppearanceQuality& quality = appearance.Quality;
    LUDUS_LOG_INFO(HUMAN_LOG,
                   "Skin texture {} to {} m per UV unit; {} seam edges differ by at most {} in colour, {} in roughness "
                   "and {} degrees in normal direction; normal alignment {}",
                   quality.MinimumMetresPerUv,
                   quality.MaximumMetresPerUv,
                   quality.SeamEdges,
                   quality.ColorSeam,
                   quality.RoughnessSeam,
                   quality.NormalSeamDegrees,
                   quality.MinimumNormalAlignment);
}

int ExportHuman(const ExportRequest& request) noexcept
{
    ExportInputs files;
    if (TryLoadInputs(request, files) == false)
    {
        return EXIT_FAILED;
    }
    const HumanFaceInputs faceInputs
    {
        .Family = Borrow(files.Family),
        .Mesh = Borrow(files.Mesh),
        .Face = Borrow(files.Face),
        .Targets = Borrow(files.Targets),
        .Recipe = Borrow(files.FaceRecipe),
    };
    const HumanAppearanceInputs inputs
    {
        .Face = faceInputs,
        .Surface = Borrow(files.Surface),
        .SurfaceMesh = Borrow(files.SurfaceMesh),
        .Maps = {files.Maps.GetData(), files.Maps.GetSize()},
        .Appearance = Borrow(files.Appearance),
    };
    MemoryGenerationCacheStore faceStore(FACE_CACHE_LIMITS);
    GenerationCoordinator faceCoordinator(faceStore);
    GenerationTrace trace(TRACE_CAPACITY);
    HumanFace face;
    HumanAppearanceReport report;
    GenerationStatus status = TryCookHumanFace(faceInputs, faceCoordinator, trace, face, report.Face);
    if (status != GenerationStatus::Success)
    {
        report.Issue = HumanAppearanceIssue::InvalidFace;
        ReportFailure(status, report, request);
        return EXIT_FAILED;
    }
    MemoryGenerationCacheStore store(APPEARANCE_CACHE_LIMITS);
    GenerationCoordinator coordinator(store);
    HumanAppearance appearance;
    status = TryCookHumanAppearance(inputs, face, coordinator, trace, appearance, report);
    StaticArray<HumanSlotMesh, HUMAN_SLOT_COUNT> meshes;
    if (status == GenerationStatus::Success && *request.Pose != '\0')
    {
        status = TryPoseHumanAppearance(inputs, Borrow(files.Pose), face, meshes, report);
    }
    if (status != GenerationStatus::Success)
    {
        ReportFailure(status, report, request);
        return EXIT_FAILED;
    }
    for (usize i = 0; i < HUMAN_SLOT_COUNT && *request.Pose == '\0'; ++i)
    {
        if (TryReadHumanSlotMesh(coordinator.GetAccepted(), static_cast<HumanSlot>(i), meshes[i]) == false)
        {
            LUDUS_LOG_ERROR(HUMAN_LOG, "Free memory before exporting again.");
            return EXIT_FAILED;
        }
    }
    if (TryWriteExport(request, files, coordinator.GetAccepted(), appearance, meshes) == false)
    {
        return EXIT_FAILED;
    }
    PrintAppearance(appearance);
    LUDUS_LOG_INFO(HUMAN_LOG,
                   "Wrote {}/{} and the resolved record {}. Import the glTF with Import scene… in World.",
                   request.Output,
                   HUMAN_EXPORT_SCENE,
                   HUMAN_EXPORT_RECORD);
    return 0;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    LogConfig config{};
    config.EnableConsole = true;
    config.EnableFile = false;
    (void)LogSystem::Initialize(config);
    if (argumentCount != EXPORT_ARGUMENT_COUNT &&
        (argumentCount != POSE_ARGUMENT_COUNT || arguments[POSE_OPTION_ARGUMENT] != POSE_OPTION))
    {
        LUDUS_LOG_ERROR(HUMAN_LOG,
                        "usage: ludus_export_human DIRECTORY FACE_RECIPE APPEARANCE_RECIPE OUTPUT_DIRECTORY "
                        "[--pose POSE]; recipes are relative to DIRECTORY and OUTPUT_DIRECTORY must exist");
        (void)LogSystem::Shutdown();
        return EXIT_USAGE;
    }
    ExportRequest request
    {
        .Directory = arguments[DIRECTORY_ARGUMENT],
        .Face = arguments[FACE_ARGUMENT],
        .Appearance = arguments[APPEARANCE_ARGUMENT],
        .Output = arguments[OUTPUT_ARGUMENT],
    };
    if (argumentCount == POSE_ARGUMENT_COUNT)
    {
        request.Pose = arguments[POSE_ARGUMENT];
    }
    const int result = ExportHuman(request);
    (void)LogSystem::Shutdown();
    return result;
}
