// ludus-cook: native replacement for the retired Python scene cooker and the
// `ludus scene` CLI commands.
//
//   ludus-cook cook SOURCE OUTPUT
//   ludus-cook pbrt ENTRY.pbrt OUTPUT [--workers N]  (best-effort pbrt-v4 import)
//   ludus-cook pbrt ENTRY.pbrt --dry-run
//   ludus-cook gltf ENTRY.{gltf,glb} {OUTPUT|--dry-run} [--workers N]  (best-effort glTF 2.0)
//   ludus-cook obj ENTRY.obj {OUTPUT|--dry-run} [--workers N]          (best-effort OBJ/MTL)
//   ludus-cook import ENTRY {OUTPUT|--dry-run} [--workers N]  (format detected from content)
//   ludus-cook scene new      PROJECT LEVEL [--name NAME] [--json]
//   ludus-cook scene open     PROJECT LEVEL [--json]
//   ludus-cook scene import   PROJECT LEVEL SOURCE [--entry FILE] [--environment FILE | --source-lighting]
//                             [--separate-sun] [--workers N] [--json]
//   ludus-cook scene dump     PROJECT LEVEL [--json]
//   ludus-cook scene assemble PROJECT LEVEL OUTPUT [--json]
//   ludus-cook scene publish  PROJECT LEVEL OUTPUT [--json]
//   ludus-cook identity migrate ROOT MANIFEST WORLD...
//   ludus-cook identity apply   ROOT MANIFEST SCHEMA WORLD OUTPUT
//   ludus-cook biome check  ROOT DEFINITION... [--palette PALETTE] [--catalog CATALOG]
//   ludus-cook biome format ROOT FILE... [--check]
//   ludus-cook biome digest ROOT DEFINITION... [--palette PALETTE]
//   ludus-cook biome classify ROOT RECIPE DEFINITION... --terrain DIR [--climate FILE]
//                             [--baseline-terrain DIR] [--baseline-climate FILE]
//   ludus-cook biome inspect  ROOT RECIPE DEFINITION... --terrain DIR [--climate FILE] --at X Z
//   ludus-cook habitat check   ROOT HABITAT
//   ludus-cook habitat plan    ROOT HABITAT --terrain DIR [--climate FILE] [--biome-recipe RECIPE DEFINITION...]
//   ludus-cook habitat inspect ROOT HABITAT --terrain DIR [--climate FILE] [--biome-recipe RECIPE DEFINITION...]
//                              --species ID --at X Z
//   ludus-cook pack check --library DIR [--library DIR]...
//   ludus-cook pack {resolve|install} PROJECT --library DIR [--library DIR]...
//   ludus-cook kit world PROJECT ASSEMBLY OUTPUT [--sun] [--player] [--walk PLAN]
//   ludus-cook sprites ROOT RECIPE OUTPUT [--check] [--untrimmed]
//
// `cook` writes OUTPUT/scene.luscn, OUTPUT/manifest.json and OUTPUT/LICENSE.txt
// and prints the manifest. `pbrt`, `gltf`, `obj` and `import` write
// OUTPUT/scene.luscn, OUTPUT/import-report.json and OUTPUT/LICENSE.txt and print
// the report; --dry-run only parses and plans and prints the report. `import`
// picks the importer from the entry's bytes, falling back to its extension. --workers N
// decodes texture images on N job workers plus the calling thread (default 0: serial);
// the output bytes do not depend on N. `scene import` reads SOURCE's directory, with --entry naming a scene file in it
// (pbrt-v4, glTF/GLB, OBJ, Ludus scene source or voxel asset (.vox, .luvox.json); omit it for the reference
// scene-v4.pbrt profile). --environment FILE selects a lighting image relative to SOURCE and --source-lighting keeps
// the source's own lighting. --separate-sun moves a compact sun of the HDR environment into a directional light.
// Without --environment or --source-lighting, a reimport starts from the options the earlier import of SOURCE recorded;
// a stored image that no longer exists fails and names both flags, and an import made before options were recorded
// reimports with the defaults and a note (docs/development/best-effort-scene-import.md#reimport-with-stored-options).
// Every `scene` command prints the level's dump (the level, its exact resident closure and byte total); --json prints
// it on one line with "schema": 1, or the error as {"schema": 1, "error": {...}}. `identity migrate` mints UUIDs once
// for version-1 World documents and atomically creates MANIFEST; it never replaces an existing manifest or edits a
// World. `identity apply` replays MANIFEST to create the version-2 World record OUTPUT, minting nothing; it never
// replaces an existing file. Paths are relative to ROOT
// (docs/architecture/object-handles-uuid.md#stage-3-uuid-authoring-records). `biome check` validates the definitions as
// one library and, with --palette, a project palette against CATALOG (default assets/catalog.json), printing each
// finding's property, message and repair; any finding exits 1. `biome format` rewrites each *.biome.json,
// *.biomepalette.json or *.biomerecipe.json in canonical form, upgrading older schemas;
// --check only reports files that would change. `biome digest` prints order-independent definition, library and palette
// digests. `biome classify` classifies a cooked terrain (DIR holds manifest.lutrn and pages.bin) and LUWTH climate with
// a recipe and prints digests and coverage; with a baseline it classifies that first, updates it and prints the
// affected region. `biome inspect` explains the sample nearest to World metres X, Z. Biome paths are relative to ROOT
// (docs/architecture/environment-generation.md#biome-definitions-eg1-implemented and
// #biome-classification-eg2-implemented). `pack check` resolves every pack of the libraries in each profile it
// declares; `pack resolve` resolves PROJECT's ludus.environment.json and reports what an installation would change,
// without writing; `pack install` publishes it (docs/architecture/open-world.md#environment-packs-la4-implemented).
// `kit world` writes an installed kit assembly as the new World OUTPUT, with a directional light and a player at the
// start of its route when asked, and PLAN as a `first_person_player --verify-walk` plan along that route. Both paths
// are relative to PROJECT and existing files are kept
// (docs/architecture/open-world.md#construction-kits-wb14-implemented). `sprites` cooks the sheet beside RECIPE into
// the LUSPR atlas OUTPUT and prints its occupancy; --check only compares OUTPUT, and --untrimmed keeps whole cells for
// comparison (docs/architecture/renderer-systems.md#atlas-backed-sprites). Exit status: 0 success, 1 failure, 2 usage,
// 3 missing host facilities, 130 cancelled.
//
// `habitat check` validates a habitat recipe, which `biome format` also rewrites; `habitat plan` derives its scores,
// sites, population limits and corridors over a cooked terrain and prints why ground, sites and corridors are absent;
// `habitat inspect` explains the planning node nearest to World metres X, Z for one species
// (docs/architecture/environment-generation.md#wildlife-habitat-and-corridors-wb08-implemented).

#include "biome_command.h"
#include "habitat_command.h"
#include "kit_command.h"
#include "pack_command.h"
#include "sprite_command.h"
#include "tool_output.h"

#include <ludus/content/identity_records/migration_manifest.h>
#include <ludus/content/identity_records/world_records.h>
#include <ludus/content/scene_cook/best_effort_import.h>
#include <ludus/content/scene_cook/scene_assets.h>
#include <ludus/content/scene_cook/scene_cook.h>
#include <ludus/foundation/base/parse_number.hpp>
#include <ludus/foundation/identity/uuid.hpp>
#include <ludus/foundation/threading/jobs.hpp>
#include <ludus/platform/entropy.h>

#include <ludus/foundation/base/config.h>

#include <initializer_list>
#include <string_view>

#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
#    include <fcntl.h>
#    include <io.h>
#    include <windows.h>

// shellapi.h needs the declarations windows.h makes first.
#    include <shellapi.h>
#else
#    include <unistd.h>
#endif

namespace
{
using ludus::foundation::Array;
using ludus::foundation::core::uint32;
using ludus::foundation::core::uint64;
using ludus::foundation::core::uint8;
using ludus::foundation::core::usize;
namespace threading = ludus::foundation::threading;
using namespace ludus::content::scene_cook;

using ludus::tools::cook::EXIT_FAILED;
using ludus::tools::cook::EXIT_OK;
using ludus::tools::cook::EXIT_USAGE;
constexpr int EXIT_UNAVAILABLE = 3;
constexpr int EXIT_CANCELLED = 130;

using ludus::tools::cook::WriteAll;

#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
/// UTF-8 copies of the command-line arguments. Windows passes main() arguments in
/// the ANSI code page, which cannot spell every path; the wide command line can.
/// outArguments holds pointers into outText and ends with a null entry, like argv.
[[nodiscard]] bool LoadUtf8Arguments(Array<char>& outText, Array<char*>& outArguments) noexcept
{
    int count = 0;
    LPWSTR* wideArguments = CommandLineToArgvW(GetCommandLineW(), &count);
    if (wideArguments == nullptr)
    {
        return false;
    }
    Array<usize> offsets;
    bool isOk = true;
    for (int i = 0; i < count && isOk == true; ++i)
    {
        // The byte count includes the terminating NUL because the length is -1.
        const int bytes =
            WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wideArguments[i], -1, nullptr, 0, nullptr, nullptr);
        const usize offset = outText.GetSize();
        isOk = bytes > 0 && offsets.TryAdd(offset) == true &&
               outText.TryResize(offset + static_cast<usize>(bytes)) == true &&
               WideCharToMultiByte(CP_UTF8,
                                   WC_ERR_INVALID_CHARS,
                                   wideArguments[i],
                                   -1,
                                   outText.GetData() + offset,
                                   bytes,
                                   nullptr,
                                   nullptr) == bytes;
    }
    (void)LocalFree(wideArguments);
    for (usize i = 0; i < offsets.GetSize() && isOk == true; ++i)
    {
        isOk = outArguments.TryAdd(outText.GetData() + offsets[i]) == true;
    }
    return isOk == true && outArguments.TryAdd(nullptr) == true;
}
#endif

[[nodiscard]] std::string_view GetView(const Array<uint8>& bytes) noexcept
{
    return std::string_view(reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize());
}

[[nodiscard]] std::span<const uint8> GetSpan(const Array<uint8>& bytes) noexcept
{
    return std::span<const uint8>(bytes.GetData(), bytes.GetSize());
}

int PrintUsage() noexcept
{
    WriteAll(2,
             "usage: ludus-cook cook SOURCE OUTPUT\n"
             "       ludus-cook cook-materials SOURCE OUTPUT\n"
             "       ludus-cook pbrt ENTRY.pbrt {OUTPUT|--dry-run} [--workers N]\n"
             "       ludus-cook gltf ENTRY.{gltf,glb} {OUTPUT|--dry-run} [--workers N]\n"
             "       ludus-cook obj ENTRY.obj {OUTPUT|--dry-run} [--workers N]\n"
             "       ludus-cook import ENTRY {OUTPUT|--dry-run} [--workers N]\n"
             "       ludus-cook scene new PROJECT LEVEL [--name NAME] [--json]\n"
             "       ludus-cook scene {open|dump} PROJECT LEVEL [--json]\n"
             "       ludus-cook scene import PROJECT LEVEL SOURCE [--entry FILE]\n"
             "                 [--environment FILE | --source-lighting] [--separate-sun] [--workers N] [--json]\n"
             "       ludus-cook scene {assemble|publish} PROJECT LEVEL OUTPUT [--json]\n"
             "       ludus-cook identity migrate ROOT MANIFEST WORLD...\n"
             "       ludus-cook identity apply ROOT MANIFEST SCHEMA WORLD OUTPUT\n"
             "       ludus-cook biome check ROOT DEFINITION... [--palette PALETTE] [--catalog CATALOG]\n"
             "       ludus-cook biome format ROOT FILE... [--check]\n"
             "       ludus-cook biome digest ROOT DEFINITION... [--palette PALETTE]\n"
             "       ludus-cook biome classify ROOT RECIPE DEFINITION... --terrain DIR [--climate FILE]"
             " [--baseline-terrain DIR] [--baseline-climate FILE]\n"
             "       ludus-cook biome inspect ROOT RECIPE DEFINITION... --terrain DIR [--climate FILE] --at X Z\n"
             "       ludus-cook habitat check ROOT HABITAT\n"
             "       ludus-cook habitat plan ROOT HABITAT --terrain DIR [--climate FILE]"
             " [--biome-recipe RECIPE DEFINITION...]\n"
             "       ludus-cook habitat inspect ROOT HABITAT --terrain DIR [--climate FILE]"
             " [--biome-recipe RECIPE DEFINITION...] --species ID --at X Z\n"
             "       ludus-cook pack check --library DIR [--library DIR]...\n"
             "       ludus-cook pack {resolve|install} PROJECT --library DIR [--library DIR]...\n"
             "       ludus-cook kit world PROJECT ASSEMBLY OUTPUT [--sun] [--player] [--walk PLAN]\n"
             "       ludus-cook sprites ROOT RECIPE OUTPUT [--check] [--untrimmed]\n");
    return EXIT_USAGE;
}

/// Write one JSON string literal (ASCII-escaped) for error reports.
void WriteJsonString(std::string_view text) noexcept
{
    static constexpr char HEX[] = "0123456789abcdef";
    WriteAll(1, "\"");
    for (const char item : text)
    {
        const uint8 value = static_cast<uint8>(item);
        if (item == '"' || item == '\\')
        {
            const char escaped[2] = {'\\', item};
            WriteAll(1, std::string_view(escaped, 2));
        }
        else if (value < 0x20)
        {
            const char escaped[6] = {'\\', 'u', '0', '0', HEX[value >> 4], HEX[value & 0xf]};
            WriteAll(1, std::string_view(escaped, 6));
        }
        else
        {
            WriteAll(1, std::string_view(&item, 1));
        }
    }
    WriteAll(1, "\"");
}

int ReportFailure(const AssetError& error, bool isJson) noexcept
{
    if (isJson == true)
    {
        WriteAll(1, "{\"schema\": 1, \"error\": {\"code\": ");
        WriteJsonString(GetAssetErrorCodeName(error.Code));
        WriteAll(1, ", \"message\": ");
        WriteJsonString(error.Message.View());
        WriteAll(1, "}}\n");
    }
    else
    {
        WriteAll(2, "error [");
        WriteAll(2, GetAssetErrorCodeName(error.Code));
        WriteAll(2, "]: ");
        WriteAll(2, error.Message.View());
        WriteAll(2, "\n");
    }
    if (error.Code == AssetErrorCode::InstallCancelled)
    {
        return EXIT_CANCELLED;
    }
    return error.Code == AssetErrorCode::MissingTools ? EXIT_UNAVAILABLE : EXIT_FAILED;
}

int RunCook(int argc, char** argv) noexcept
{
    constexpr usize OUTPUT_ARGUMENT = 3;
    if (argc != 4)
    {
        return PrintUsage();
    }
    CookResult result;
    CookError error;
    const bool shouldPreserveMaterials = std::string_view(argv[1]) == "cook-materials";
    const bool isCooked =
        shouldPreserveMaterials == true ? CookMaterials(argv[2], result, error) : Cook(argv[2], result, error);
    if (isCooked == false || WriteCook(argv[OUTPUT_ARGUMENT], result, error) == false)
    {
        WriteAll(2, "conversion failed: ");
        WriteAll(2, error.Message.View());
        WriteAll(2, "\n");
        return EXIT_FAILED;
    }
    WriteAll(1, GetView(result.Manifest));
    return EXIT_OK;
}

/// Largest `--workers` value: JobSystemConfig::WorkerCount's range.
constexpr uint64 MAX_DECODE_WORKERS = 64;

/// Parse the value of `--workers`.
[[nodiscard]] bool ParseWorkers(std::string_view text, uint32& outWorkers) noexcept
{
    uint64 value = 0;
    if (ludus::foundation::ParseUint64(text.data(), text.size(), value) !=
            ludus::foundation::NumberParseStatus::Success ||
        value > MAX_DECODE_WORKERS)
    {
        return false;
    }
    outWorkers = static_cast<uint32>(value);
    return true;
}

/// Start the texture decode job system that `--workers` asks for; zero workers keeps it
/// uninitialized so the importer decodes serially.
[[nodiscard]] bool StartDecodeWorkers(uint32 workers, threading::JobSystem& outSystem) noexcept
{
    if (workers == 0)
    {
        return true;
    }
    if (outSystem.Initialize({ .WorkerCount = workers }) != threading::JobStatus::Ok)
    {
        WriteAll(2, "cannot start the texture decode workers\n");
        return false;
    }
    return true;
}

/// Signature shared by the best-effort importers.
using BestEffortImporter = bool (*)(std::string_view entryFile,
                                    const BestEffortOptions& options,
                                    BestEffortResult& outResult,
                                    CookError& outError,
                                    const Cancellation* cancelOrNull) noexcept;

int RunBestEffort(int argc, char** argv, BestEffortImporter importer) noexcept
{
    // ludus-cook FORMAT ENTRY {OUTPUT|--dry-run} [--workers N]
    constexpr int ARGUMENT_COUNT = 4;
    constexpr int WORKERS_FLAG_INDEX = ARGUMENT_COUNT;
    constexpr int WORKERS_VALUE_INDEX = WORKERS_FLAG_INDEX + 1;
    constexpr int ARGUMENT_COUNT_WITH_WORKERS = WORKERS_VALUE_INDEX + 1;
    uint32 workers = 0;
    const bool hasWorkers = argc == ARGUMENT_COUNT_WITH_WORKERS;
    if ((argc != ARGUMENT_COUNT && hasWorkers == false) ||
        (hasWorkers == true && (std::string_view(argv[WORKERS_FLAG_INDEX]) != "--workers" ||
                                ParseWorkers(argv[WORKERS_VALUE_INDEX], workers) == false)))
    {
        return PrintUsage();
    }
    threading::JobSystem decodeJobs;
    if (StartDecodeWorkers(workers, decodeJobs) == false)
    {
        return EXIT_UNAVAILABLE;
    }
    BestEffortOptions options;
    options.IsDryRun = std::string_view(argv[3]) == "--dry-run";
    options.JobsOrNull = workers == 0 ? nullptr : &decodeJobs;
    BestEffortResult result;
    CookError error;
    const bool isImported = importer(argv[2], options, result, error, nullptr);
    WriteAll(1, GetView(result.Report));
    if (isImported == false || (options.IsDryRun == false && WriteBestEffortImport(argv[3], result, error) == false))
    {
        WriteAll(2, "import failed: ");
        WriteAll(2, error.Message.View());
        WriteAll(2, "\n");
        return error.Result == ludus::content::Status::Cancelled ? EXIT_CANCELLED : EXIT_FAILED;
    }
    return EXIT_OK;
}

/// Parsed `scene` command line.
struct SceneCommand
{
    std::string_view Action;
    std::string_view Project;
    std::string_view Level;
    std::string_view Operand;
    std::string_view Name = "Scene";
    /// `--entry`: scene file inside SOURCE; empty selects the reference profile.
    std::string_view Entry;
    /// `--environment`: lighting image relative to SOURCE.
    std::string_view Environment;
    uint32 Workers = 0;
    bool IsJson = false;
    /// `--source-lighting`: keep the source's lighting instead of the stored options.
    bool IsSourceLighting = false;
    /// `--separate-sun`: AssetOptions::ShouldSeparateSun, added to the stored options of a reimport.
    bool ShouldSeparateSun = false;
};

[[nodiscard]] bool ParseScene(int argc, char** argv, SceneCommand& outCommand) noexcept
{
    std::string_view positional[4];
    usize count = 0;
    for (int i = 2; i < argc; ++i)
    {
        const std::string_view argument = argv[i];
        if (argument == "--json")
        {
            outCommand.IsJson = true;
        }
        else if (argument == "--name" && i + 1 < argc)
        {
            outCommand.Name = argv[++i];
        }
        else if (argument == "--entry" && i + 1 < argc)
        {
            outCommand.Entry = argv[++i];
        }
        else if (argument == "--environment" && i + 1 < argc)
        {
            outCommand.Environment = argv[++i];
        }
        else if (argument == "--source-lighting")
        {
            outCommand.IsSourceLighting = true;
        }
        else if (argument == "--separate-sun")
        {
            outCommand.ShouldSeparateSun = true;
        }
        else if (argument == "--workers" && i + 1 < argc)
        {
            if (ParseWorkers(argv[++i], outCommand.Workers) == false)
            {
                return false;
            }
        }
        else if (count < 4 && argument.starts_with("--") == false)
        {
            positional[count++] = argument;
        }
        else
        {
            return false;
        }
    }
    if (count < 3)
    {
        return false;
    }
    outCommand.Action = positional[0];
    outCommand.Project = positional[1];
    outCommand.Level = positional[2];
    outCommand.Operand = positional[3];
    const std::string_view action = outCommand.Action;
    const bool hasOperand = action == "import" || action == "assemble" || action == "publish";
    const bool isKnown = hasOperand == true || action == "new" || action == "open" || action == "dump";
    const bool hasImportOptions = outCommand.Entry.empty() == false || outCommand.Environment.empty() == false ||
                                  outCommand.IsSourceLighting == true || outCommand.ShouldSeparateSun == true;
    if (action != "import" && (outCommand.Workers != 0 || hasImportOptions == true))
    {
        return false;
    }
    if (outCommand.Environment.empty() == false && outCommand.IsSourceLighting == true)
    {
        return false;
    }
    return isKnown == true && (count == 4) == hasOperand && (action == "new" || outCommand.Name == "Scene");
}

/// Join `parts` into `outMessage`, truncated to its capacity.
void JoinMessage(std::initializer_list<std::string_view> parts, ludus::content::MessageText& outMessage) noexcept
{
    usize length = 0;
    for (const std::string_view part : parts)
    {
        for (const char item : part)
        {
            if (length < ludus::content::MAX_MESSAGE_BYTES)
            {
                outMessage.Data[length++] = item;
            }
        }
    }
    outMessage.Length = length;
    outMessage.Data[length] = '\0';
}

/// Start a reimport from the options the earlier import of SOURCE recorded, unless the command chose its own.
/// `outStored` keeps the recorded text that `inoutOptions` borrows. Fails, naming the repairs, when the recorded
/// environment image no longer exists.
[[nodiscard]] bool ApplyStoredImportOptions(const SceneCommand& command,
                                            AssetOptions& inoutOptions,
                                            StoredImportOptions& outStored,
                                            AssetError& outError) noexcept
{
    inoutOptions.SourceEntry = command.Entry;
    inoutOptions.EnvironmentFile = command.Environment;
    inoutOptions.ShouldSeparateSun = command.ShouldSeparateSun;
    if (command.Environment.empty() == false || command.IsSourceLighting == true)
    {
        return true;
    }
    if (ReadStoredImportOptions(command.Project, command.Operand, inoutOptions, outStored, outError) == false)
    {
        return false;
    }
    if (outStored.State == StoredImportOptionsState::NotRecorded)
    {
        WriteAll(2,
                 "note: this source was imported before Ludus recorded import options; reimporting with the "
                 "default options (source lighting). Pass --environment FILE to choose a lighting image.\n");
        return true;
    }
    if (outStored.IsEnvironmentFound == false)
    {
        outError.Code = AssetErrorCode::UnsupportedScene;
        JoinMessage({"The stored environment ",
                     outStored.EnvironmentFile.GetView(),
                     " no longer exists in the scene source folder. Pass --environment FILE to choose another "
                     "image, or --source-lighting to import without one."},
                    outError.Message);
        return false;
    }
    inoutOptions.EnvironmentFile = outStored.EnvironmentFile.GetView();
    inoutOptions.ShouldSeparateSun = command.ShouldSeparateSun == true || outStored.ShouldSeparateSun == true;
    return true;
}

int RunScene(int argc, char** argv) noexcept
{
    SceneCommand command;
    if (ParseScene(argc, argv, command) == false)
    {
        return PrintUsage();
    }
    threading::JobSystem decodeJobs;
    if (StartDecodeWorkers(command.Workers, decodeJobs) == false)
    {
        return EXIT_UNAVAILABLE;
    }
    const ludus::foundation::identity::EntropySource entropy = ludus::platform::GetSystemEntropySource();
    AssetOptions options;
    options.EntropyOrNull = &entropy;
    options.JobsOrNull = command.Workers == 0 ? nullptr : &decodeJobs;
    AssetError error;
    Array<uint8> level;
    bool isOk = true;
    if (command.Action == "new")
    {
        Array<uint8> created;
        isOk = CreateLevel(command.Name, options, created, error) == true &&
               SaveLevel(command.Project, command.Level, GetSpan(created), nullptr, level, error) == true;
    }
    else
    {
        isOk = OpenLevel(command.Project, command.Level, level, error);
        StoredImportOptions stored;
        SceneImportCacheReport cacheReport;
        if (isOk == true && command.Action == "import")
        {
            options.CacheReportOrNull = &cacheReport;
            isOk = ApplyStoredImportOptions(command, options, stored, error) == true &&
                   ImportSavedLevel(command.Project, command.Level, command.Operand, options, level, error) == true;
            options.CacheReportOrNull = nullptr;
            if (isOk == true && cacheReport.Outcome != SceneImportCacheOutcome::Disabled)
            {
                const auto writeUnsigned = [](uint64 value) noexcept {
                    constexpr usize MAX_DIGITS = 20;
                    constexpr uint64 DECIMAL_BASE = 10;
                    char digits[MAX_DIGITS]{};
                    usize count = 0;
                    do
                    {
                        digits[MAX_DIGITS - 1 - count] = static_cast<char>('0' + (value % DECIMAL_BASE));
                        value /= DECIMAL_BASE;
                        ++count;
                    } while (value != 0 && count < MAX_DIGITS);
                    WriteAll(2, std::string_view(digits + MAX_DIGITS - count, count));
                };
                WriteAll(2, "import cache: ");
                WriteAll(2, GetSceneImportCacheOutcomeName(cacheReport.Outcome));
                WriteAll(2, " (hits=");
                writeUnsigned(cacheReport.Hits);
                WriteAll(2, ", misses=");
                writeUnsigned(cacheReport.Misses);
                WriteAll(2, ", corrupt=");
                writeUnsigned(cacheReport.CorruptEntries);
                WriteAll(2, ", evicted=");
                writeUnsigned(cacheReport.EvictedEntries);
                WriteAll(2, ", stored=");
                writeUnsigned(cacheReport.StoredBytes);
                WriteAll(2, ", budget=");
                writeUnsigned(cacheReport.BudgetBytes);
                WriteAll(2, ")\n");
            }
        }
        else if (isOk == true && command.Action == "assemble")
        {
            Array<uint8> bundle;
            isOk = AssembleLevel(command.Project, GetSpan(level), {}, bundle, error) == true &&
                   WriteFileAtomically(command.Operand, GetSpan(bundle), error) == true;
        }
        else if (isOk == true && command.Action == "publish")
        {
            Array<uint8> published;
            isOk =
                PublishLevel(command.Project, GetSpan(level), command.Operand, DumpLayout::Canonical, published, error);
        }
    }
    Array<uint8> dump;
    const DumpLayout layout = command.IsJson == true ? DumpLayout::Line : DumpLayout::Indented;
    if (isOk == false || DumpLevel(command.Project, GetSpan(level), {}, layout, dump, error) == false)
    {
        return ReportFailure(error, command.IsJson);
    }
    if (command.IsJson == true)
    {
        // {"schema": 1, **payload}
        WriteAll(1, "{\"schema\": 1, ");
        WriteAll(1, GetView(dump).substr(1));
    }
    else
    {
        WriteAll(1, GetView(dump));
    }
    return EXIT_OK;
}
namespace identity_records = ludus::content::identity_records;

int ReportIdentityFailure(const identity_records::IdentityRecordError& error) noexcept
{
    WriteAll(2, "error [");
    WriteAll(2, identity_records::GetIdentityRecordStatusName(error.Status));
    WriteAll(2, "]: ");
    WriteAll(2, error.Message.View());
    WriteAll(2, "\n");
    return error.Status == identity_records::IdentityRecordStatus::EntropyUnavailable ? EXIT_UNAVAILABLE : EXIT_FAILED;
}

/// Read one file below ROOT, describing a failure in `outError`.
[[nodiscard]] bool ReadIdentityInput(std::string_view root,
                                     std::string_view path,
                                     usize cap,
                                     ludus::content::Bytes& outBytes,
                                     identity_records::IdentityRecordError& outError) noexcept
{
    const ludus::content::Status status = ludus::content::ReadFile(root, path, cap, outBytes);
    if (status == ludus::content::Status::Ok)
    {
        return true;
    }
    outError.Status = status == ludus::content::Status::Limit ? identity_records::IdentityRecordStatus::Limit
                                                              : identity_records::IdentityRecordStatus::IoError;
    const bool isSet = outError.Message.Set(path);
    static_cast<void>(isSet);
    return false;
}

int RunIdentityMigrate(int argc, char** argv) noexcept
{
    if (argc < 6)
    {
        return PrintUsage();
    }
    const std::string_view root = argv[3];
    const std::string_view manifestPath = argv[4];
    identity_records::IdentityRecordError error;
    ludus::content::Bytes existing;
    if (ludus::content::ReadFile(root, manifestPath, identity_records::MAX_MANIFEST_BYTES, existing) !=
        ludus::content::Status::NotFound)
    {
        // Checked before minting; PublishMigrationManifest still refuses a manifest that appears later.
        error.Status = identity_records::IdentityRecordStatus::AlreadyExists;
        const bool isSet =
            error.Message.Set("the manifest already exists (or cannot be inspected); it is never regenerated");
        static_cast<void>(isSet);
        return ReportIdentityFailure(error);
    }
    const usize count = static_cast<usize>(argc - 5);
    Array<ludus::content::Bytes> documents;
    Array<identity_records::MigrationSource> sources;
    if (documents.TryResize(count) == false || sources.TryResize(count) == false)
    {
        error.Status = identity_records::IdentityRecordStatus::OutOfMemory;
        return ReportIdentityFailure(error);
    }
    for (usize i = 0; i < count; ++i)
    {
        const std::string_view path = argv[5 + i];
        if (ReadIdentityInput(root, path, identity_records::MAX_WORLD_DOCUMENT_BYTES, documents[i], error) == false)
        {
            return ReportIdentityFailure(error);
        }
        sources[i] = { .Path = path, .WorldJson = documents[i].String() };
    }
    const ludus::foundation::identity::EntropySource entropy = ludus::platform::GetSystemEntropySource();
    identity_records::MigrationManifest manifest;
    if (identity_records::GenerateMigrationManifest({sources.GetData(), sources.GetSize()}, entropy, manifest, error) !=
            identity_records::IdentityRecordStatus::Success ||
        identity_records::PublishMigrationManifest(root, manifestPath, manifest, error) !=
            identity_records::IdentityRecordStatus::Success)
    {
        return ReportIdentityFailure(error);
    }
    return EXIT_OK;
}

int RunIdentityApply(int argc, char** argv) noexcept
{
    if (argc != 8)
    {
        return PrintUsage();
    }
    const std::string_view root = argv[3];
    const std::string_view worldPath = argv[6];
    const std::string_view outputPath = argv[7];
    identity_records::IdentityRecordError error;
    ludus::content::Bytes manifestJson;
    ludus::content::Bytes schemaJson;
    ludus::content::Bytes worldJson;
    if (ReadIdentityInput(root, argv[4], identity_records::MAX_MANIFEST_BYTES, manifestJson, error) == false ||
        ReadIdentityInput(root, argv[5], identity_records::MAX_WORLD_SCHEMA_BYTES, schemaJson, error) == false ||
        ReadIdentityInput(root, worldPath, identity_records::MAX_WORLD_DOCUMENT_BYTES, worldJson, error) == false)
    {
        return ReportIdentityFailure(error);
    }
    identity_records::MigrationManifest manifest;
    Array<identity_records::EntityReferenceProperty> references;
    ludus::content::Bytes output;
    if (manifest.Read(manifestJson.String(), error) != identity_records::IdentityRecordStatus::Success ||
        identity_records::ReadEntityReferenceProperties(schemaJson.String(), references, error) !=
            identity_records::IdentityRecordStatus::Success ||
        identity_records::ApplyWorldMigration(manifest,
                                              { .Path = worldPath, .WorldJson = worldJson.String() },
                                              {references.GetData(), references.GetSize()},
                                              output,
                                              error) != identity_records::IdentityRecordStatus::Success)
    {
        return ReportIdentityFailure(error);
    }
    // A null expected digest creates OUTPUT and refuses to replace any existing file, including WORLD.
    const ludus::content::Status saved = ludus::content::SaveFile(root, outputPath, output.Data(), nullptr);
    if (saved != ludus::content::Status::Ok)
    {
        error.Status = saved == ludus::content::Status::Conflict ? identity_records::IdentityRecordStatus::AlreadyExists
                                                                 : identity_records::IdentityRecordStatus::IoError;
        const bool isSet = error.Message.Set(outputPath);
        static_cast<void>(isSet);
        return ReportIdentityFailure(error);
    }
    return EXIT_OK;
}

int RunIdentity(int argc, char** argv) noexcept
{
    const std::string_view action = argc >= 3 ? std::string_view(argv[2]) : std::string_view{};
    if (action == "migrate")
    {
        return RunIdentityMigrate(argc, argv);
    }
    if (action == "apply")
    {
        return RunIdentityApply(argc, argv);
    }
    return PrintUsage();
}
int RunCommand(int argc, char** argv) noexcept
{
    if (argc >= 2 && (std::string_view(argv[1]) == "cook" || std::string_view(argv[1]) == "cook-materials"))
    {
        return RunCook(argc, argv);
    }
    if (argc >= 2 && std::string_view(argv[1]) == "pbrt")
    {
        return RunBestEffort(argc, argv, ImportPbrtBestEffort);
    }
    if (argc >= 2 && std::string_view(argv[1]) == "gltf")
    {
        return RunBestEffort(argc, argv, ImportGltfBestEffort);
    }
    if (argc >= 2 && std::string_view(argv[1]) == "obj")
    {
        return RunBestEffort(argc, argv, ImportObjBestEffort);
    }
    if (argc >= 2 && std::string_view(argv[1]) == "import")
    {
        return RunBestEffort(argc, argv, ImportSceneBestEffort);
    }
    if (argc >= 2 && std::string_view(argv[1]) == "scene")
    {
        return RunScene(argc, argv);
    }
    if (argc >= 2 && std::string_view(argv[1]) == "identity")
    {
        return RunIdentity(argc, argv);
    }
    if (argc >= 2 && std::string_view(argv[1]) == "biome")
    {
        const int status = ludus::tools::cook::RunBiome(argc, argv);
        return status == EXIT_USAGE ? PrintUsage() : status;
    }
    if (argc >= 2 && std::string_view(argv[1]) == "habitat")
    {
        const int status = ludus::tools::cook::RunHabitat(argc, argv);
        return status == EXIT_USAGE ? PrintUsage() : status;
    }
    if (argc >= 2 && std::string_view(argv[1]) == "pack")
    {
        const int status = ludus::tools::cook::RunPack(argc, argv);
        return status == EXIT_USAGE ? PrintUsage() : status;
    }
    if (argc >= 2 && std::string_view(argv[1]) == "kit")
    {
        const int status = ludus::tools::cook::RunKit(argc, argv);
        return status == EXIT_USAGE ? PrintUsage() : status;
    }
    if (argc >= 2 && std::string_view(argv[1]) == "sprites")
    {
        const int status = ludus::tools::cook::RunSprites(argc, argv);
        return status == EXIT_USAGE ? PrintUsage() : status;
    }
    return PrintUsage();
}
} // namespace

int main(int argc, char** argv)
{
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
    // The ANSI-code-page argv is replaced by the UTF-8 wide command line.
    (void)argc;
    (void)argv;
    // Write reports byte for byte, without "\n" to "\r\n" translation.
    (void)_setmode(1, _O_BINARY);
    (void)_setmode(2, _O_BINARY);
    Array<char> text;
    Array<char*> arguments;
    if (LoadUtf8Arguments(text, arguments) == false)
    {
        WriteAll(2, "ludus-cook: the command line is not valid Unicode\n");
        return EXIT_USAGE;
    }
    return RunCommand(static_cast<int>(arguments.GetSize() - 1), arguments.GetData());
#else
    return RunCommand(argc, argv);
#endif
}
