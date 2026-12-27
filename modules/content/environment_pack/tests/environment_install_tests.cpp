// LA4 resolution and installation over the packs that ship with the engine: portable locks and closures, findings that
// leave the project untouched, project overrides, updates, and optional climate and audio bindings.
#include <ludus/content/environment_pack/environment_install.h>

#include <ludus/audio/content/definitions.h>
#include <ludus/content/scene_cook/scene_assets.h>
#include <ludus/content/weather/climate_cook.h>

#include <test_files.hpp>

#include <catch2/catch_test_macros.hpp>

#include <initializer_list>
#include <span>
#include <string>
#include <string_view>

namespace
{
using namespace ludus::content::environment_pack;
namespace content = ludus::content;
namespace scene_cook = ludus::content::scene_cook;
namespace weather = ludus::content::weather;
namespace test_support = ludus::test_support;
using ludus::foundation::Array;
using ludus::foundation::String;
using ludus::foundation::uint32;
using ludus::foundation::uint8;
using ludus::foundation::usize;

constexpr std::string_view PACKS = LUDUS_ENVIRONMENT_PACKS_DIR;
constexpr std::string_view AUTHORING = LUDUS_ENVIRONMENT_AUTHORING_DIR;
constexpr std::string_view MEADOW_MANIFEST = "ludus.meadow/environment.pack.json";
constexpr std::string_view GROUND_MANIFEST = "ludus.ground/environment.pack.json";
constexpr std::string_view MEADOW_PALETTE = "ludus.meadow/meadow.biomepalette.json";
constexpr std::string_view LOCK = "environment-packs/environment.lock.json";
constexpr std::string_view CREDITS = "environment-packs/credits/CREDITS.txt";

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

/// Replace one spelling in a file; the spelling must occur.
void ReplaceInFile(const std::string& path, std::string_view before, std::string_view after)
{
    std::string text = ReadText(path);
    const std::string::size_type at = text.find(before);
    INFO(path);
    INFO(before);
    REQUIRE(at != std::string::npos);
    WriteText(path, text.replace(at, before.size(), after));
}

/// Combined digest of a directory's relative paths and contents, independent of listing order and location.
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

/// Scratch copy of the shipped library with two clean projects beside it.
class Workspace final
{
public:
    Workspace()
    {
        String path;
        REQUIRE(test_support::CreateScratchDirectory("ludus-environment-pack", path) == true);
        mRoot = std::string(path.GetView());
        REQUIRE(test_support::CopyTree(PACKS, GetLibrary()) == true);
        REQUIRE(test_support::CreateDirectories(GetProject("first")) == true);
        REQUIRE(test_support::CreateDirectories(GetProject("second")) == true);
    }
    Workspace(const Workspace&) = delete;
    Workspace& operator=(const Workspace&) = delete;
    ~Workspace()
    {
        static_cast<void>(test_support::RemoveTree(mRoot));
    }

    [[nodiscard]] std::string GetLibrary() const
    {
        return Join(mRoot, "library");
    }
    [[nodiscard]] std::string GetProject(std::string_view name) const
    {
        return Join(mRoot, name);
    }

private:
    std::string mRoot;
};

struct Outcome final
{
    PackStatus Status = PackStatus::Success;
    PackFindings Findings{};
    EnvironmentResolution Resolution{};
};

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

EnvironmentProjectSource SelectMeadow()
{
    return MakeSelection({MakeRequirement("ludus.meadow", { .Major = 1 })});
}

/// Load the library, resolve and install, stopping at the first rejected step.
Outcome Install(const std::string& library,
                const std::string& project,
                const EnvironmentProjectSource& source,
                EnvironmentInstallMode mode = EnvironmentInstallMode::Publish)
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

/// The installation must be rejected for one binding, offer a repair and leave the project as it was.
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

EnvironmentProjectSource ReadSource(const std::string& project)
{
    EnvironmentProjectSource source{};
    PackFindings findings{};
    REQUIRE(ReadEnvironmentProjectSource(project, source, findings) == PackStatus::Success);
    return source;
}

/// Resource ID that a palette source binds to a slot of the meadow biome.
std::string FindBoundResource(const std::string& palettePath, std::string_view slot)
{
    const std::string text = ReadText(palettePath);
    const std::string::size_type at = text.find("\"" + std::string(slot) + "\"");
    REQUIRE(at != std::string::npos);
    const std::string_view key = "\"resource\": \"";
    const std::string::size_type begin = text.find(key, at) + key.size();
    return text.substr(begin, text.find('"', begin) - begin);
}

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

/// Import the authoring scene into a project and return one of its mesh or material IDs.
std::string ImportOwnAsset(const std::string& project, std::string_view prefix)
{
    const std::string source = Join(project, "art");
    REQUIRE(test_support::CreateDirectories(source) == true);
    REQUIRE(test_support::CopyRegularFile(Join(AUTHORING, "ground.luscene.json"), Join(source, "own.luscene.json")) ==
            true);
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
    const std::string catalog = ReadText(Join(project, "assets/catalog.json"));
    const std::string::size_type begin = catalog.find(prefix);
    REQUIRE(begin != std::string::npos);
    return catalog.substr(begin, catalog.find('"', begin) - begin);
}

/// One schedule that holds one mild preset over a square kilometre.
Array<uint8> CookClimate()
{
    weather::WeatherPresetSource preset{};
    preset.Id = 1;
    preset.TemperatureCelsius = 14;
    preset.RelativeHumidity = 0.5;
    preset.FogScaleHeightMetres = 100;
    const weather::WeatherScheduleEntrySource entry{ .PresetId = 1, .HoldTicks = 60, .BlendTicks = 0 };
    const weather::WeatherScheduleSource schedule{ .Id = 10, .Entries = {&entry, 1}, .LoopStartEntry = 0 };
    const weather::ClimateSource climate
    {
        .Id = 7,
        .Revision = 1,
        .TicksPerSecond = 60,
        .DomainWorld = { .MinimumX = -500, .MinimumZ = -500, .MaximumX = 500, .MaximumZ = 500 },
        .DefaultScheduleId = 10,
        .Presets = {&preset, 1},
        .Schedules = {&schedule, 1},
        .Regions = {},
    };
    Array<uint8> blob;
    REQUIRE(weather::TryCookClimate(climate, blob).Status == weather::ClimateCookStatus::Success);
    return blob;
}

void WriteGrassOverride(const std::string& project, std::string_view mesh)
{
    WriteText(Join(project, "art/overrides.biomepalette.json"),
              "{\"schema\": 1, \"id\": \"palette.own\", \"revision\": 1, \"bindings\": [{\"biome\": \"biome.meadow\", "
              "\"slot\": \"grass\", \"assets\": [{\"resource\": \"" +
                  std::string(mesh) + "\", \"weight\": 1}]}]}");
}
} // namespace

TEST_CASE("Two clean projects and a relocated library resolve to the same installation", "[environment_pack]")
{
    const Workspace workspace;
    const std::string first = workspace.GetProject("first");
    const std::string second = workspace.GetProject("second");
    const Outcome original = Install(workspace.GetLibrary(), first, SelectMeadow());
    RequireInstalled(original);
    REQUIRE(original.Resolution.Packs.GetSize() == 2);

    const std::string relocated = workspace.GetProject("moved sdk/share/Ludus/environment_packs");
    REQUIRE(test_support::CreateDirectories(workspace.GetProject("moved sdk/share/Ludus")) == true);
    REQUIRE(test_support::CopyTree(workspace.GetLibrary(), relocated) == true);
    const Outcome moved = Install(relocated, second, SelectMeadow());
    RequireInstalled(moved);
    CHECK(original.Resolution.LockDigest == moved.Resolution.LockDigest);
    CHECK(HashTree(first) == HashTree(second));

    // The lock names no machine path, and an unchanged installation is stable.
    const std::string lock = ReadText(Join(first, LOCK));
    CHECK(lock.find(workspace.GetLibrary()) == std::string::npos);
    const Outcome again = Install(workspace.GetLibrary(), first, ReadSource(first));
    RequireInstalled(again);
    CHECK(HashTree(first) == HashTree(second));
}

TEST_CASE("An installation holds the reachable closure and its credits", "[environment_pack]")
{
    const Workspace workspace;
    const std::string project = workspace.GetProject("first");
    RequireInstalled(Install(workspace.GetLibrary(), project, SelectMeadow()));
    const std::string palette = Join(workspace.GetLibrary(), MEADOW_PALETTE);
    const std::string catalog = ReadText(Join(project, "assets/catalog.json"));
    for (const std::string_view slot : {"autumn_ground", "grass", "ground", "shrubs", "stones"})
    {
        CHECK(catalog.find(FindBoundResource(palette, slot)) != std::string::npos);
    }
    // A cooked mesh names no material, so the pack binds one to every mesh, LOD levels included.
    const std::string lock = ReadText(Join(project, LOCK));
    CHECK(lock.find("materials[" + FindBoundResource(palette, "grass") + "]") != std::string::npos);
    CHECK(lock.find("lods[" + FindBoundResource(palette, "shrubs") + "]") != std::string::npos);
    CHECK(lock.find("\"distance_metres\"") != std::string::npos);
    // Import records of the pack's authoring scenes are not reachable from a binding.
    CHECK(catalog.find("\"scene/") == std::string::npos);
    CHECK(catalog.find("\"lighting/") == std::string::npos);

    const std::string credits = ReadText(Join(project, CREDITS));
    CHECK(credits.find("ludus.ground 1.0.0") != std::string::npos);
    CHECK(credits.find("ludus.meadow 1.0.0") != std::string::npos);
    CHECK(credits.find("License: MIT") != std::string::npos);
    CHECK(ReadText(Join(project, "environment-packs/credits/ludus.meadow/ludus.txt")) ==
          ReadText(Join(workspace.GetLibrary(), "ludus.meadow/notices/LICENSE.txt")));
}

TEST_CASE("Missing references name the binding and leave the project unchanged", "[environment_pack]")
{
    const Workspace workspace;
    const std::string library = workspace.GetLibrary();
    SECTION("palette resource")
    {
        const std::string mesh = FindBoundResource(Join(library, MEADOW_PALETTE), "grass");
        ReplaceInFile(Join(library, MEADOW_PALETTE), mesh, "mesh/absent");
        RequireRejected(workspace,
                        SelectMeadow(),
                        PackFindingCode::MissingReference,
                        "palette[biome.meadow/grass]",
                        "mesh/absent");
    }
    SECTION("asset of an undeclared pack")
    {
        ReplaceInFile(Join(library, MEADOW_MANIFEST), "[{\"id\": \"ludus.ground\", \"version\": \"1.0.0\"}]", "[]");
        RequireRejected(workspace,
                        SelectMeadow(),
                        PackFindingCode::MissingReference,
                        "palette[biome.meadow/",
                        "depends on");
    }
    SECTION("definition file")
    {
        REQUIRE(test_support::RemoveFile(Join(library, "ludus.meadow/biomes/meadow.biome.json")) == true);
        RequireRejected(workspace, SelectMeadow(), PackFindingCode::MissingReference, "definitions[", "meadow.biome");
    }
    SECTION("stored artifact")
    {
        const Outcome checked =
            Install(library, workspace.GetProject("second"), SelectMeadow(), EnvironmentInstallMode::Check);
        RequireInstalled(checked);
        REQUIRE(test_support::RemoveTree(Join(library, "ludus.meadow/assets/objects")) == true);
        RequireRejected(workspace, SelectMeadow(), PackFindingCode::CorruptAsset, "palette[biome.meadow/", "");
    }
    SECTION("pack")
    {
        RequireRejected(workspace,
                        MakeSelection({MakeRequirement("ludus.coast", { .Major = 1 })}),
                        PackFindingCode::MissingPack,
                        "packs[ludus.coast]",
                        "ludus.coast");
    }
}

TEST_CASE("Version conflicts and unsupported profiles are rejected before installation", "[environment_pack]")
{
    const Workspace workspace;
    const std::string library = workspace.GetLibrary();
    SECTION("no compatible version")
    {
        ReplaceInFile(Join(library, GROUND_MANIFEST), "\"version\": \"1.0.0\"", "\"version\": \"2.0.0\"");
        RequireRejected(workspace,
                        SelectMeadow(),
                        PackFindingCode::VersionConflict,
                        "dependencies[ludus.ground]",
                        "ludus.meadow requires ludus.ground 1.0.0");
    }
    SECTION("two incompatible requirements")
    {
        REQUIRE(test_support::CopyTree(Join(library, "ludus.ground"), Join(library, "ludus.ground.2")) == true);
        ReplaceInFile(Join(library, "ludus.ground.2/environment.pack.json"),
                      "\"version\": \"1.0.0\"",
                      "\"version\": \"2.0.0\"");
        ReplaceInFile(Join(library, "environment.packs.json"),
                      "\"ludus.meadow\"",
                      "\"ludus.meadow\", \"ludus.ground.2\"");
        RequireRejected(workspace,
                        MakeSelection({MakeRequirement("ludus.meadow", { .Major = 1 }),
                                       MakeRequirement("ludus.ground", { .Major = 2 })}),
                        PackFindingCode::VersionConflict,
                        "dependencies[ludus.ground]",
                        "the project requires ludus.ground 2.0.0, but ludus.meadow requires 1.0.0");
    }
    SECTION("profile")
    {
        EnvironmentProjectSource source = SelectMeadow();
        REQUIRE(source.Project.Profile.TryAssign("handheld-720p30") == ludus::foundation::StringStatus::Ok);
        RequireRejected(workspace, source, PackFindingCode::UnsupportedProfile, "profiles", "handheld-720p30");
    }
}

TEST_CASE("Resolution keeps the oldest version that satisfies every requirement", "[environment_pack]")
{
    const Workspace workspace;
    const std::string library = workspace.GetLibrary();
    const std::string project = workspace.GetProject("first");
    RequireInstalled(Install(library, project, SelectMeadow()));
    const content::Digest before = HashTree(project);
    REQUIRE(test_support::CopyTree(Join(library, "ludus.meadow"), Join(library, "ludus.meadow.next")) == true);
    ReplaceInFile(Join(library, "ludus.meadow.next/environment.pack.json"),
                  "\"version\": \"1.0.0\"",
                  "\"version\": \"1.1.0\"");
    ReplaceInFile(Join(library, "environment.packs.json"),
                  "\"ludus.meadow\"",
                  "\"ludus.meadow\", \"ludus.meadow.next\"");

    // A newer pack in the library does not change an existing project until the project asks for it.
    RequireInstalled(Install(library, project, ReadSource(project)));
    CHECK(HashTree(project) == before);
    EnvironmentProjectSource source = ReadSource(project);
    source.Project.Packs[0].Minimum = { .Major = 1, .Minor = 1 };
    const Outcome updated = Install(library, project, source);
    RequireInstalled(updated);
    CHECK(updated.Resolution.Packs[1].Version == PackVersion{ .Major = 1, .Minor = 1 });
    CHECK(ReadSource(project).Project.Packs[0].Minimum == PackVersion{ .Major = 1, .Minor = 1 });

    // Two packs cannot share a version with different contents.
    ReplaceInFile(Join(library, "ludus.meadow.next/environment.pack.json"),
                  "\"version\": \"1.1.0\"",
                  "\"version\":  \"1.0.0\"");
    const Outcome duplicate = Install(library, project, ReadSource(project));
    REQUIRE(duplicate.Status == PackStatus::Rejected);
    CHECK(duplicate.Findings.Items[0].Code == PackFindingCode::DuplicateIdentifier);
}

TEST_CASE("A preset pins indirect releases independently of the declared minimum", "[environment_pack]")
{
    const Workspace workspace;
    const std::string library = workspace.GetLibrary();
    const std::string project = workspace.GetProject("first");
    REQUIRE(test_support::CopyTree(Join(library, "ludus.ground"), Join(library, "ludus.ground.next")) == true);
    ReplaceInFile(Join(library, "ludus.ground.next/environment.pack.json"), "\"1.0.0\"", "\"1.2.0\"");
    ReplaceInFile(Join(library, "environment.packs.json"),
                  "\"ludus.ground\"",
                  "\"ludus.ground\", \"ludus.ground.next\"");
    EnvironmentProjectSource source = SelectMeadow();
    EnvironmentPackLibrary packs{};
    PackFindings findings{};
    const std::string_view root = library;
    REQUIRE(LoadEnvironmentPackLibrary({&root, 1}, packs, findings) == PackStatus::Success);
    EnvironmentResolution preview{};
    REQUIRE(
        ResolveEnvironment(project, source.Project, packs, preview, findings, EnvironmentVersionPreference::Newest) ==
        PackStatus::Success);
    REQUIRE(preview.Packs.GetSize() == 2);
    CHECK(preview.Packs[0].Version == PackVersion{ .Major = 1, .Minor = 2 });
    for (const ResolvedEnvironmentPack& pack : preview.Packs)
    {
        REQUIRE(source.Project.Pins.TryAdd({ .Id = pack.Id, .Version = pack.Version, .PackDigest = pack.PackDigest }) ==
                true);
    }
    RequireInstalled(Install(library, project, source));
    EnvironmentProjectSource reopened = ReadSource(project);
    REQUIRE(reopened.Project.Packs.GetSize() == 1);
    CHECK(reopened.Project.Packs[0].Minimum == PackVersion{ .Major = 1 });
    const Outcome pinned = Install(library, project, reopened);
    RequireInstalled(pinned);
    CHECK(pinned.Resolution.LockDigest == preview.LockDigest);
    REQUIRE(test_support::RemoveTree(Join(library, "ludus.ground.next")) == true);
    ReplaceInFile(Join(library, "environment.packs.json"), ", \"ludus.ground.next\"", "");
    RequireRejected(workspace, reopened, PackFindingCode::VersionConflict, "pins[ludus.ground]", "1.2.0");
}

TEST_CASE("Local palette slots override a shared preset without editing either source", "[environment_pack]")
{
    const Workspace workspace;
    const std::string library = workspace.GetLibrary();
    const std::string project = workspace.GetProject("first");
    const std::string mesh = ImportOwnAsset(project, "mesh/");
    WriteGrassOverride(project, mesh);
    const std::string local = Join(project, "art/overrides.biomepalette.json");
    const std::string original = ReadText(local);
    EnvironmentProjectSource source = SelectMeadow();
    REQUIRE(source.Project.Palette.Set("art/overrides.biomepalette.json") == true);
    REQUIRE(source.Project.PaletteSource.TryAssign(ReadText(Join(library, MEADOW_PALETTE))) ==
            ludus::foundation::StringStatus::Ok);
    RequireInstalled(Install(library, project, source));
    const std::string palette = Join(project, "environment-packs/environment.biomepalette.json");
    CHECK(FindBoundResource(palette, "grass") == mesh);
    CHECK(FindBoundResource(palette, "stones") == FindBoundResource(Join(library, MEADOW_PALETTE), "stones"));
    CHECK(ReadText(local) == original);
    const EnvironmentProjectSource reopened = ReadSource(project);
    CHECK(reopened.Project.PaletteSource.GetView() == source.Project.PaletteSource.GetView());
}

TEST_CASE("A project override replaces one binding for that project only", "[environment_pack]")
{
    const Workspace workspace;
    const std::string library = workspace.GetLibrary();
    const std::string first = workspace.GetProject("first");
    const std::string second = workspace.GetProject("second");
    RequireInstalled(Install(library, first, SelectMeadow()));
    RequireInstalled(Install(library, second, SelectMeadow()));
    const content::Digest sharedPack = HashTree(library);
    const content::Digest otherProject = HashTree(second);

    const std::string ownMesh = ImportOwnAsset(first, "mesh/");
    WriteGrassOverride(first, ownMesh);
    EnvironmentProjectSource source = ReadSource(first);
    REQUIRE(source.Project.Palette.Set("art/overrides.biomepalette.json") == true);
    RequireInstalled(Install(library, first, source));

    const std::string palette = Join(first, "environment-packs/environment.biomepalette.json");
    CHECK(FindBoundResource(palette, "grass") == ownMesh);
    CHECK(FindBoundResource(palette, "stones") == FindBoundResource(Join(library, MEADOW_PALETTE), "stones"));
    CHECK(HashTree(library) == sharedPack);
    CHECK(HashTree(second) == otherProject);

    // An override that names nothing is the project's own finding.
    WriteGrassOverride(first, "mesh/absent");
    RequireRejected(workspace,
                    ReadSource(first),
                    PackFindingCode::MissingReference,
                    "palette[biome.meadow/grass]",
                    "the project's assets/catalog.json");
}

TEST_CASE("A project material replaces the material of a pack mesh", "[environment_pack]")
{
    const Workspace workspace;
    const std::string library = workspace.GetLibrary();
    const std::string project = workspace.GetProject("first");
    RequireInstalled(Install(library, project, SelectMeadow()));
    const std::string grass = FindBoundResource(Join(library, MEADOW_PALETTE), "grass");
    PackMeshMaterial entry{};
    REQUIRE(entry.Mesh.Set(grass) == true);
    REQUIRE(entry.Material.Set(ImportOwnAsset(project, "material/")) == true);
    EnvironmentProjectSource source = ReadSource(project);
    REQUIRE(source.Project.Materials.TryAdd(entry) == true);
    RequireInstalled(Install(library, project, source));
    CHECK(ReadSource(project).Project.Materials.GetSize() == 1);
    const std::string lock = ReadText(Join(project, LOCK));
    const std::string::size_type at = lock.find("materials[" + grass + "]");
    REQUIRE(at != std::string::npos);
    CHECK(lock.find(entry.Material.View(), at) < lock.find("\"binding\"", at));

    // A mesh nothing binds would silently have no effect.
    source = ReadSource(project);
    REQUIRE(source.Project.Materials[0].Mesh.Set("mesh/absent") == true);
    RequireRejected(workspace,
                    source,
                    PackFindingCode::MissingReference,
                    "materials[mesh/absent]",
                    "No palette binding");
}

TEST_CASE("Restricted terms of a LOD level are reported", "[environment_pack]")
{
    const Workspace workspace;
    const std::string manifest = Join(workspace.GetLibrary(), MEADOW_MANIFEST);
    const std::string text = ReadText(manifest);
    const std::string_view key = "\"mesh\": \"";
    const std::string::size_type begin = text.find(key, text.find("\"levels\"")) + key.size();
    const std::string level = text.substr(begin, text.find('"', begin) - begin);
    ReplaceInFile(manifest,
                  "\"credits\": [",
                  "\"credits\": [{\"id\": \"scan\", \"title\": \"Scanned shrub\", \"attribution\": \"A scanner\", "
                  "\"source\": \"https://example.com/shrub\", \"license\": \"Evaluation only\", "
                  "\"redistribution\": \"restricted\", \"covers\": [\"" +
                      level + "\"]},");
    const Outcome installed = Install(workspace.GetLibrary(), workspace.GetProject("first"), SelectMeadow());
    RequireInstalled(installed);
    REQUIRE(installed.Findings.Items.GetSize() == 1);
    CHECK(installed.Findings.Items[0].Code == PackFindingCode::RedistributionRestricted);
    CHECK(installed.Findings.Items[0].Binding.GetView().starts_with("lods[mesh/") == true);
}

TEST_CASE("Installation refuses to overwrite project work", "[environment_pack]")
{
    const Workspace workspace;
    const std::string project = workspace.GetProject("first");
    SECTION("edited generated file")
    {
        RequireInstalled(Install(workspace.GetLibrary(), project, SelectMeadow()));
        const std::string biome = Join(project, "environment-packs/biomes/biome.meadow.biome.json");
        WriteText(biome, ReadText(biome) + "\n");
        RequireRejected(workspace,
                        ReadSource(project),
                        PackFindingCode::ProjectConflict,
                        "environment-packs/biomes/biome.meadow.biome.json",
                        "was edited or removed");
    }
    SECTION("unrelated folder")
    {
        WriteText(Join(project, "environment-packs/notes.txt"), "mine");
        RequireRejected(workspace, SelectMeadow(), PackFindingCode::ProjectConflict, "environment-packs", "");
    }
    SECTION("changed selection")
    {
        RequireInstalled(Install(workspace.GetLibrary(), project, SelectMeadow()));
        const EnvironmentProjectSource stale = ReadSource(project);
        const std::string path = Join(project, ENVIRONMENT_PROJECT_FILE);
        WriteText(path, ReadText(path) + "\n");
        RequireRejected(workspace,
                        stale,
                        PackFindingCode::ProjectConflict,
                        "environment-packs",
                        ENVIRONMENT_PROJECT_FILE);
    }
}

TEST_CASE("Climate and audio bindings install with their credits and update cleanly", "[environment_pack]")
{
    const Workspace workspace;
    const std::string meadow = Join(workspace.GetLibrary(), "ludus.meadow");
    const std::string project = workspace.GetProject("first");
    const Array<uint8> blob = CookClimate();
    REQUIRE(test_support::WriteFile(Join(meadow, "climates/mild.luwth"), {blob.GetData(), blob.GetSize()}) == true);

    ludus::audio::content::Sound sound{};
    REQUIRE(sound.Id.Set("sound/wind") == true);
    REQUIRE(sound.Bus.Set("bus/ambience") == true);
    REQUIRE(sound.Group.Set("group/ambience") == true);
    REQUIRE(sound.Variations[0].Set("audio/wind") == true);
    sound.VariationCount = 1;
    content::Bytes definition;
    content::Bytes catalogBytes;
    content::Catalog catalog;
    REQUIRE(ludus::audio::content::WriteSound(sound, definition) == content::Status::Ok);
    content::Resource soundEntry{};
    content::Resource sourceEntry{};
    soundEntry.Type = content::Kind::Sound;
    sourceEntry.Type = content::Kind::AudioSource;
    REQUIRE(soundEntry.Id.Set("sound/wind") == true);
    REQUIRE(soundEntry.Path.Set("wind.sound.json") == true);
    REQUIRE(sourceEntry.Id.Set("audio/wind") == true);
    REQUIRE(sourceEntry.Path.Set("wind.wav") == true);
    REQUIRE(catalog.Put(soundEntry) == content::Status::Ok);
    REQUIRE(catalog.Put(sourceEntry) == content::Status::Ok);
    REQUIRE(catalog.Write(catalogBytes) == content::Status::Ok);
    WriteText(Join(meadow, "content/catalog.json"), catalogBytes.String());
    WriteText(Join(meadow, "content/wind.sound.json"), definition.String());
    WriteText(Join(meadow, "content/wind.wav"), "recorded bytes");
    ReplaceInFile(Join(meadow, "environment.pack.json"),
                  "\"credits\": [",
                  "\"climates\": [{\"id\": \"mild\", \"path\": \"climates/mild.luwth\"}],\n"
                  "  \"audio\": [{\"id\": \"wind\", \"resource\": \"sound/wind\"}],\n"
                  "  \"credits\": [{\"id\": \"wind\", \"title\": \"Wind recording\", \"attribution\": \"A recordist\", "
                  "\"source\": \"https://example.com/wind\", \"license\": \"Evaluation only\", "
                  "\"redistribution\": \"restricted\", \"covers\": [\"audio/wind\"]},");

    const Outcome installed = Install(workspace.GetLibrary(), project, SelectMeadow());
    RequireInstalled(installed);
    REQUIRE(installed.Findings.Items.GetSize() == 1);
    CHECK(installed.Findings.Items[0].Code == PackFindingCode::RedistributionRestricted);
    CHECK(installed.Findings.Items[0].IsBlocking == false);
    CHECK(installed.Findings.Items[0].Binding.GetView() == "audio/wind");
    CHECK(ReadText(Join(project, LOCK)).find("\"restricted_bindings\"") != std::string::npos);
    CHECK(ReadText(Join(project, "environment-packs/climates/mild.luwth")).size() == blob.GetSize());
    CHECK(ReadText(Join(project, "content/environment-packs/ludus.meadow/wind.wav")) == "recorded bytes");
    CHECK(ReadText(Join(project, "content/catalog.json")).find("environment-packs/ludus.meadow/wind.wav") !=
          std::string::npos);
    CHECK(ReadText(Join(project, CREDITS)).find("Terms: may not be redistributed") != std::string::npos);

    // A remapped project cue can name a sound supplied only by the selected release. The project states
    // the binding, while the pack must install and credit both the definition and its recording.
    const std::string destination = workspace.GetProject("second");
    EnvironmentProjectSource preset = SelectMeadow();
    REQUIRE(preset.Project.RecipeSource.TryAssign(ReadText(Join(meadow, "recipes/meadow.biomerecipe.json"))) ==
            ludus::foundation::StringStatus::Ok);
    PackAudio overrideCue{};
    REQUIRE(overrideCue.Id.TryAssign("wind") == ludus::foundation::StringStatus::Ok);
    overrideCue.Resource = soundEntry.Id;
    REQUIRE(preset.Project.Audio.TryAdd(overrideCue) == true);
    RequireInstalled(Install(workspace.GetLibrary(), destination, preset, EnvironmentInstallMode::Check));
    CHECK(test_support::IsExistingPath(Join(destination, "content/catalog.json")) == false);
    const Outcome remapped = Install(workspace.GetLibrary(), destination, preset);
    RequireInstalled(remapped);
    REQUIRE(remapped.Findings.Items.GetSize() == 1);
    CHECK(remapped.Findings.Items[0].Binding.GetView() == "audio/wind");
    CHECK(ReadText(Join(destination, "content/environment-packs/ludus.meadow/wind.wav")) == "recorded bytes");
    CHECK(ReadText(Join(destination, CREDITS)).find("Wind recording") != std::string::npos);
    CHECK(ReadText(Join(destination, LOCK)).find(R"("source": "project")") != std::string::npos);

    // Clearing the selection removes what the previous lock installed outside the shared asset store.
    EnvironmentProjectSource cleared = ReadSource(project);
    cleared.Project.Packs.Clear();
    RequireInstalled(Install(workspace.GetLibrary(), project, cleared));
    CHECK(test_support::IsExistingPath(Join(project, "content/environment-packs/ludus.meadow/wind.wav")) == false);
    CHECK(ReadText(Join(project, "content/catalog.json")).find("sound/wind") == std::string::npos);
    CHECK(test_support::IsExistingPath(Join(project, "environment-packs/biomes")) == false);
}
