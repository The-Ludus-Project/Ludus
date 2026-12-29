#include "kit_command.h"
#include "biome_command_io.h"
#include "native_files.h"
#include "pack_command.h"
#include "tool_output.h"

#include <ludus/content/content.h>
#include <ludus/content/environment_pack/construction_kit.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <span>
#include <string_view>

namespace ludus::tools::cook
{
namespace
{
using foundation::Array;
using foundation::core::float64;
using foundation::core::uint8;
using foundation::core::usize;
namespace environment_pack = content::environment_pack;

/// How close the character comes to each point of a walk plan. A joint is at most 6 m wide, so passing within this
/// distance of its centre is passing through it.
constexpr float64 WALK_WITHIN_METRES = 0.2;

/// Parsed `kit world` command line.
struct KitArguments final
{
    std::string_view Project;
    std::string_view Assembly;
    std::string_view World;
    std::string_view WalkPlan;
    environment_pack::KitWorldOptions Options{};
};

[[nodiscard]] bool TryParseArguments(int argc, char** argv, KitArguments& outArguments) noexcept
{
    constexpr int COMMAND_INDEX = 2;
    if (argc <= COMMAND_INDEX || std::string_view(argv[COMMAND_INDEX]) != "world")
    {
        return false;
    }
    for (int i = COMMAND_INDEX + 1; i < argc; ++i)
    {
        const std::string_view argument = argv[i];
        if (argument == "--sun")
        {
            outArguments.Options.HasSun = true;
        }
        else if (argument == "--player")
        {
            outArguments.Options.HasPlayer = true;
        }
        else if (argument == "--walk" && i + 1 < argc)
        {
            ++i;
            outArguments.WalkPlan = argv[i];
        }
        else if (argument.starts_with("--") == true || outArguments.World.empty() == false)
        {
            return false;
        }
        else if (outArguments.Project.empty() == true)
        {
            outArguments.Project = argument;
        }
        else if (outArguments.Assembly.empty() == true)
        {
            outArguments.Assembly = argument;
        }
        else
        {
            outArguments.World = argument;
        }
    }
    return outArguments.World.empty() == false;
}

/// Find an installed assembly, listing the installed ones when there is none of that name.
[[nodiscard]] const environment_pack::KitAssembly* FindAssemblyOrNull(const environment_pack::InstalledKit& installed,
                                                                      std::string_view id) noexcept
{
    for (const environment_pack::KitAssembly& assembly : installed.Assemblies)
    {
        if (assembly.Id.GetView() == id)
        {
            return &assembly;
        }
    }
    WriteAll(2, "kit: the project has no installed assembly '");
    WriteAll(2, id);
    WriteAll(2, "'\n  repair: ");
    if (installed.Assemblies.IsEmpty() == true)
    {
        WriteAll(2, "install a pack with assemblies, for example ludus.village, with `ludus-cook pack install`.\n");
        return nullptr;
    }
    WriteAll(2, "use one of");
    for (const environment_pack::KitAssembly& assembly : installed.Assemblies)
    {
        WriteAll(2, " ");
        WriteAll(2, assembly.Id.GetView());
    }
    WriteAll(2, "\n");
    return nullptr;
}

/// Create a new project file and its folder. An existing file is kept: a World is edited after it was written.
[[nodiscard]] bool CreateFile(std::string_view root, std::string_view path, std::span<const uint8> bytes) noexcept
{
    constexpr std::string_view UNWRITABLE =
        ": the file cannot be written\n  repair: use a relative path in a writable folder of the project.\n";
    if (content::ValidPath(path) == false)
    {
        return ReportFailure(path, UNWRITABLE);
    }
    const std::string_view::size_type nameStart = path.rfind('/');
    if (nameStart != std::string_view::npos)
    {
        const std::string_view parent = path.substr(0, nameStart);
        Array<char> folder;
        if (folder.TryAddRange({root.data(), root.size()}) == false || folder.TryAdd('/') == false ||
            folder.TryAddRange({parent.data(), parent.size()}) == false ||
            content::scene_cook::detail::MakeDirectories({folder.GetData(), folder.GetSize()}) != content::Status::Ok)
        {
            return ReportFailure(path, UNWRITABLE);
        }
    }
    const content::Status status = content::SaveFile(root, path, bytes, nullptr);
    if (status == content::Status::Conflict)
    {
        return ReportFailure(path,
                             ": the file already exists and was kept\n  repair: choose another name or remove it.\n");
    }
    return status == content::Status::Ok || ReportFailure(path, UNWRITABLE) == true;
}

/// A `first_person_player --verify-walk` plan through every point after the start.
[[nodiscard]] bool TryWriteWalkPlan(const environment_pack::KitLayout& layout, Array<uint8>& outPlan) noexcept
{
    // Each step holds two numbers of at most 24 characters and less than 40 characters of text.
    constexpr usize MAX_STEP_BYTES = 96;
    Array<uint8> storage;
    if (storage.TryResize((layout.Walk.GetSize() + 1) * MAX_STEP_BYTES) == false)
    {
        return false;
    }
    foundation::parsing::JsonWriter writer(std::span<uint8>(storage.GetData(), storage.GetSize()));
    writer.Raw("{\"version\": 1, \"steps\": [");
    for (usize i = 1; i < layout.Walk.GetSize(); ++i)
    {
        writer.Raw(i == 1 ? "\n  {\"walkTo\": [" : ",\n  {\"walkTo\": [");
        writer.Number(layout.Walk[i].X);
        writer.Raw(", ");
        writer.Number(layout.Walk[i].Z);
        writer.Raw("], \"within\": ");
        writer.Number(WALK_WITHIN_METRES);
        writer.Raw("}");
    }
    writer.Raw("\n]}");
    std::span<const uint8> output;
    if (writer.Finish(output) != foundation::parsing::ParseStatus::Ok || storage.TryResize(output.size()) == false)
    {
        return false;
    }
    outPlan.Swap(storage);
    return true;
}

[[nodiscard]] int RunWorld(const KitArguments& arguments) noexcept
{
    environment_pack::InstalledKit installed{};
    environment_pack::PackFindings findings{};
    if (ReportPackStatus(environment_pack::ReadInstalledKit(arguments.Project, installed, findings), findings) == false)
    {
        return EXIT_FAILED;
    }
    const environment_pack::KitAssembly* assemblyOrNull = FindAssemblyOrNull(installed, arguments.Assembly);
    if (assemblyOrNull == nullptr)
    {
        return EXIT_FAILED;
    }
    environment_pack::KitLayout layout{};
    if (ReportPackStatus(environment_pack::PlaceKitAssembly(installed.Kit, *assemblyOrNull, layout, findings),
                         findings) == false)
    {
        return EXIT_FAILED;
    }
    const bool hasRouteOption = arguments.Options.HasPlayer == true || arguments.WalkPlan.empty() == false;
    if (hasRouteOption == true && layout.Walk.IsEmpty() == true)
    {
        static_cast<void>(
            ReportFailure(arguments.Assembly, ": the assembly has no route\n  repair: omit --player and --walk.\n"));
        return EXIT_FAILED;
    }
    Array<uint8> world;
    findings.Items.Clear();
    if (ReportPackStatus(
            environment_pack::TryWriteKitWorld(installed.Kit, *assemblyOrNull, layout, arguments.Options, world),
            findings) == false ||
        CreateFile(arguments.Project, arguments.World, {world.GetData(), world.GetSize()}) == false)
    {
        return EXIT_FAILED;
    }
    if (arguments.WalkPlan.empty() == false)
    {
        Array<uint8> plan;
        if (TryWriteWalkPlan(layout, plan) == false)
        {
            WriteAll(2, "kit: memory is unavailable\n");
            return EXIT_FAILED;
        }
        if (CreateFile(arguments.Project, arguments.WalkPlan, {plan.GetData(), plan.GetSize()}) == false)
        {
            return EXIT_FAILED;
        }
    }
    WriteAll(1, arguments.World);
    WriteAll(1, ": ");
    WriteUnsigned(1, layout.Pieces.GetSize());
    WriteAll(1, " pieces, ");
    WriteUnsigned(1, layout.Walk.GetSize());
    WriteAll(1, " walk points\n");
    return EXIT_OK;
}
} // namespace

int RunKit(int argc, char** argv) noexcept
{
    KitArguments arguments{};
    return TryParseArguments(argc, argv, arguments) == true ? RunWorld(arguments) : EXIT_USAGE;
}
} // namespace ludus::tools::cook
