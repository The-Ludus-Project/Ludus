#include "environment_workspace.h"

#include <ludus/content/scene_cook/scene_assets.h>

#include <test_files.hpp>

#include <catch2/catch_test_macros.hpp>

namespace ludus::content::environment_pack::tests
{
namespace
{
namespace test_support = ludus::test_support;
using ludus::foundation::Array;
using ludus::foundation::String;
using ludus::foundation::uint8;
using ludus::foundation::usize;

constexpr std::string_view PACKS = LUDUS_ENVIRONMENT_PACKS_DIR;
constexpr std::string_view AUTHORING = LUDUS_ENVIRONMENT_AUTHORING_DIR;

void GenerateSequentialUuid(void* context, uint8 (&outBytes)[16]) noexcept
{
    uint8& next = *static_cast<uint8*>(context);
    for (uint8& byte : outBytes)
    {
        byte = 0;
    }
    ++next;
    outBytes[15] = next;
}
} // namespace

std::string Join(std::string_view parent, std::string_view child)
{
    return std::string(parent) + "/" + std::string(child);
}

std::string ReadText(const std::string& path)
{
    String text;
    INFO(path);
    REQUIRE(test_support::ReadFile(path, text) == true);
    return std::string(text.GetView());
}

void WriteText(const std::string& path, std::string_view text)
{
    REQUIRE(test_support::WriteFile(path, {reinterpret_cast<const uint8*>(text.data()), text.size()}) == true);
}

void ReplaceInFile(const std::string& path, std::string_view before, std::string_view after)
{
    std::string text = ReadText(path);
    const std::string::size_type at = text.find(before);
    INFO(path);
    INFO(before);
    REQUIRE(at != std::string::npos);
    WriteText(path, text.replace(at, before.size(), after));
}

content::Digest HashTree(const std::string& root)
{
    struct Context final
    {
        std::string_view Root;
        content::Digest Combined{};
        bool IsOk = true;
    } context{ .Root = root };
    const auto visit = [](const test_support::DirectoryEntry& entry, void* data) noexcept {
        Context& state = *static_cast<Context*>(data);
        String bytes;
        // The project lock coordinates processes and holds no content.
        if (entry.IsRegularFile == false || entry.Name == ".scene-writer.lock")
        {
            return;
        }
        content::Hasher hasher;
        std::string_view relative = entry.Path;
        relative.remove_prefix(state.Root.size());
        const bool isRead = test_support::ReadFile(entry.Path, bytes);
        const std::string_view text = bytes.GetView();
        state.IsOk = state.IsOk == true && isRead == true &&
                     hasher.Add({reinterpret_cast<const uint8*>(relative.data()), relative.size()}) == true &&
                     hasher.Add({reinterpret_cast<const uint8*>(text.data()), text.size()}) == true;
        const content::Digest digest = hasher.Finish();
        for (usize i = 0; i < sizeof(digest.Data); ++i)
        {
            state.Combined.Data[i] = static_cast<uint8>(state.Combined.Data[i] ^ digest.Data[i]);
        }
    };
    REQUIRE(test_support::VisitDirectory(root, test_support::DirectoryWalk::Recursive, visit, &context) == true);
    REQUIRE(context.IsOk == true);
    return context.Combined;
}

Workspace::Workspace()
{
    String path;
    REQUIRE(test_support::CreateScratchDirectory("ludus-environment-pack", path) == true);
    mRoot = std::string(path.GetView());
    REQUIRE(test_support::CopyTree(PACKS, GetLibrary()) == true);
    REQUIRE(test_support::CreateDirectories(GetProject("first")) == true);
    REQUIRE(test_support::CreateDirectories(GetProject("second")) == true);
}

Workspace::~Workspace()
{
    static_cast<void>(test_support::RemoveTree(mRoot));
}

std::string Workspace::GetLibrary() const
{
    return Join(mRoot, "library");
}

std::string Workspace::GetProject(std::string_view name) const
{
    return Join(mRoot, name);
}

PackRequirement MakeRequirement(std::string_view id, PackVersion minimum)
{
    PackRequirement requirement{ .Minimum = minimum };
    REQUIRE(requirement.Id.TryAssign(id) == ludus::foundation::StringStatus::Ok);
    return requirement;
}

EnvironmentProjectSource MakeSelection(std::initializer_list<PackRequirement> packs)
{
    EnvironmentProjectSource source{};
    REQUIRE(source.Project.Profile.TryAssign(DEFAULT_ENVIRONMENT_PROFILE) == ludus::foundation::StringStatus::Ok);
    for (const PackRequirement& pack : packs)
    {
        REQUIRE(source.Project.Packs.TryAdd(pack) == true);
    }
    return source;
}

EnvironmentProjectSource ReadSource(const std::string& project)
{
    EnvironmentProjectSource source{};
    PackFindings findings{};
    REQUIRE(ReadEnvironmentProjectSource(project, source, findings) == PackStatus::Success);
    return source;
}

Outcome Install(const std::string& library,
                const std::string& project,
                const EnvironmentProjectSource& source,
                EnvironmentInstallMode mode)
{
    Outcome outcome{};
    EnvironmentPackLibrary packs{};
    const std::string_view roots[] = {library};
    outcome.Status = LoadEnvironmentPackLibrary({roots, 1}, packs, outcome.Findings);
    if (outcome.Status == PackStatus::Success)
    {
        outcome.Status = ResolveEnvironment(project, source.Project, packs, outcome.Resolution, outcome.Findings);
    }
    if (outcome.Status == PackStatus::Success)
    {
        PackFindings installed{};
        outcome.Status = InstallEnvironment(project, outcome.Resolution, &source, mode, installed);
        if (outcome.Status != PackStatus::Success)
        {
            outcome.Findings.Items.Swap(installed.Items);
        }
    }
    return outcome;
}

void RequireInstalled(const Outcome& outcome)
{
    if (outcome.Findings.Items.IsEmpty() == false)
    {
        UNSCOPED_INFO(outcome.Findings.Items[0].Binding.GetView());
        UNSCOPED_INFO(outcome.Findings.Items[0].Message.View());
    }
    REQUIRE(outcome.Status == PackStatus::Success);
}

void RequireRejected(const Workspace& workspace,
                     const EnvironmentProjectSource& source,
                     PackFindingCode code,
                     // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the binding, then the message text.
                     std::string_view binding,
                     std::string_view message)
{
    const std::string project = workspace.GetProject("first");
    const content::Digest before = HashTree(project);
    const Outcome outcome = Install(workspace.GetLibrary(), project, source);
    REQUIRE(outcome.Status == PackStatus::Rejected);
    REQUIRE(outcome.Findings.HasBlocking() == true);
    const PackFinding& finding = outcome.Findings.Items[0];
    INFO(finding.Binding.GetView());
    INFO(finding.Message.View());
    CHECK(finding.Code == code);
    CHECK(finding.Binding.GetView().find(binding) != std::string_view::npos);
    CHECK(finding.Message.View().find(message) != std::string_view::npos);
    CHECK(finding.Repair.View().empty() == false);
    CHECK(HashTree(project) == before);
}

std::string ImportOwnAsset(const std::string& project, std::string_view prefix)
{
    // One import provides every asset of the scene.
    if (test_support::IsExistingPath(Join(project, "assets/catalog.json")) == false)
    {
        const std::string source = Join(project, "art");
        REQUIRE(test_support::CreateDirectories(source) == true);
        REQUIRE(test_support::CopyRegularFile(Join(AUTHORING, "ground.luscene.json"),
                                              Join(source, "own.luscene.json")) == true);
        Array<uint8> level;
        Array<uint8> imported;
        scene_cook::AssetError error{};
        uint8 seed = 0;
        const scene_cook::UuidSource uuids{ .Generate = GenerateSequentialUuid, .ContextOrNull = &seed };
        scene_cook::AssetOptions options{};
        options.SourceEntry = "own.luscene.json";
        options.UuidsOrNull = &uuids;
        REQUIRE(scene_cook::CreateLevel("own", options, level, error) == true);
        const bool isImported =
            scene_cook::ImportScene(project, source, {level.GetData(), level.GetSize()}, options, imported, error);
        INFO(error.Message.View());
        REQUIRE(isImported == true);
    }
    const std::string catalog = ReadText(Join(project, "assets/catalog.json"));
    const std::string::size_type begin = catalog.find(prefix);
    REQUIRE(begin != std::string::npos);
    return catalog.substr(begin, catalog.find('"', begin) - begin);
}
} // namespace ludus::content::environment_pack::tests
