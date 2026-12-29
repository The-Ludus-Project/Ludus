// Installed-SDK evidence for LA4 environment packs: two clean projects resolve and install the packs that ship with the
// SDK to equal locks, then one project overrides an asset while the shared packs and the other project stay unchanged.
// The construction kit installs into a third project and its samples become Worlds. CI also runs this consumer against
// a relocated copy of the SDK. See docs/architecture/open-world.md#environment-packs-la4-implemented.
#include <ludus/content/content.h>
#include <ludus/content/environment_pack/construction_kit.h>
#include <ludus/content/environment_pack/environment_install.h>
#include <ludus/content/procedural/biome/biome_source.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>

#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>

#include <unistd.h>

namespace
{
namespace content = ludus::content;
namespace environment_pack = ludus::content::environment_pack;
namespace procedural = ludus::content::procedural;
using environment_pack::PackStatus;
using ludus::foundation::Array;
using ludus::foundation::uint8;
using ludus::foundation::usize;

constexpr std::string_view MEADOW = "ludus.meadow";
constexpr std::string_view VILLAGE = "ludus.village";
constexpr std::string_view OVERRIDE_PATH = "overrides.biomepalette.json";

/// Two project folders below one scratch directory, removed on every exit.
struct Scratch final
{
    std::string Root;

    explicit Scratch(const char* path) : Root(path) {}
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    ~Scratch()
    {
        std::error_code ignored;
        std::filesystem::remove_all(Root, ignored);
    }
};

[[nodiscard]] bool ReadLock(std::string_view project, content::Bytes& outBytes) noexcept
{
    constexpr usize MAX_LOCK_BYTES = usize{1} << 20;
    return content::ReadFile(project, "environment-packs/environment.lock.json", MAX_LOCK_BYTES, outBytes) ==
           content::Status::Ok;
}

/// Select a pack, resolve and install it, and return the resolution's digests.
[[nodiscard]] bool TryInstall(std::string_view project,
                              std::string_view packName,
                              bool hasOverride,
                              content::Digest& outLock,
                              content::Digest& outPack) noexcept
{
    constexpr std::string_view LIBRARIES[] = {LUDUS_ENVIRONMENT_PACKS_DIR};
    environment_pack::EnvironmentPackLibrary library;
    environment_pack::EnvironmentProjectSource source;
    environment_pack::EnvironmentResolution resolution;
    environment_pack::PackFindings findings;
    if (environment_pack::LoadEnvironmentPackLibrary({LIBRARIES, 1}, library, findings) != PackStatus::Success ||
        environment_pack::ReadEnvironmentProjectSource(project, source, findings) != PackStatus::Success)
    {
        return false;
    }
    if (source.HasFile == false)
    {
        environment_pack::PackRequirement requirement{};
        requirement.Minimum.Major = 1;
        if (requirement.Id.TryAssign(packName) != ludus::foundation::StringStatus::Ok ||
            source.Project.Packs.TryAdd(requirement) == false)
        {
            return false;
        }
    }
    if (hasOverride == true && source.Project.Palette.Set(OVERRIDE_PATH) == false)
    {
        return false;
    }
    if (environment_pack::ResolveEnvironment(project, source.Project, library, resolution, findings) !=
            PackStatus::Success ||
        environment_pack::InstallEnvironment(project,
                                             resolution,
                                             &source,
                                             environment_pack::EnvironmentInstallMode::Publish,
                                             findings) != PackStatus::Success)
    {
        return false;
    }
    for (const environment_pack::ResolvedEnvironmentPack& pack : resolution.Packs)
    {
        if (pack.Id.GetView() == packName)
        {
            outPack = pack.PackDigest;
        }
    }
    outLock = resolution.LockDigest;
    return resolution.Packs.GetSize() == (packName == MEADOW ? 2 : 1);
}

/// Install the construction kit into a clean project and write each of its sample assemblies as a World (WB14).
[[nodiscard]] bool ExerciseInstalledKit(std::string_view project) noexcept
{
    constexpr usize SAMPLE_COUNT = 2;
    content::Digest lock{};
    content::Digest pack{};
    environment_pack::InstalledKit installed;
    environment_pack::PackFindings findings;
    if (TryInstall(project, VILLAGE, false, lock, pack) == false ||
        environment_pack::ReadInstalledKit(project, installed, findings) != PackStatus::Success ||
        installed.Assemblies.GetSize() != SAMPLE_COUNT)
    {
        return false;
    }
    for (const environment_pack::KitAssembly& assembly : installed.Assemblies)
    {
        environment_pack::KitLayout layout;
        Array<uint8> world;
        if (environment_pack::PlaceKitAssembly(installed.Kit, assembly, layout, findings) != PackStatus::Success ||
            layout.Walk.IsEmpty() == true ||
            environment_pack::TryWriteKitWorld(installed.Kit,
                                               assembly,
                                               layout,
                                               { .IdentitySeed = {}, .HasSun = true, .HasPlayer = true },
                                               world) != PackStatus::Success ||
            world.IsEmpty() == true)
        {
            return false;
        }
    }
    return true;
}

/// Bind the meadow's summer ground to the autumn material, which the first installation added to the project.
[[nodiscard]] bool TryWriteOverride(std::string_view project) noexcept
{
    content::Bytes bytes;
    procedural::BiomePalette installed;
    procedural::BiomePalette overrides;
    procedural::BiomeSourceReport report;
    Array<uint8> source;
    if (content::ReadFile(project,
                          "environment-packs/environment.biomepalette.json",
                          procedural::MAX_BIOME_SOURCE_BYTES,
                          bytes) != content::Status::Ok ||
        procedural::TryReadBiomePaletteSource(bytes.String(), installed, report) != procedural::BiomeStatus::Success ||
        overrides.Id.TryAssign("palette.sdk_consumer") != ludus::foundation::StringStatus::Ok)
    {
        return false;
    }
    procedural::BiomePaletteBinding ground;
    for (const procedural::BiomePaletteBinding& binding : installed.Bindings)
    {
        if (binding.Slot.GetView() == "autumn_ground")
        {
            ground = binding;
        }
    }
    return ground.Assets.GetSize() == 1 && ground.Slot.TryAssign("ground") == ludus::foundation::StringStatus::Ok &&
           overrides.Bindings.TryAdd(ground) == true &&
           procedural::TryWriteBiomePaletteSource(overrides, source) == procedural::BiomeStatus::Success &&
           content::SaveFile(project, OVERRIDE_PATH, {source.GetData(), source.GetSize()}, nullptr) ==
               content::Status::Ok;
}
} // namespace

bool ExerciseInstalledEnvironmentPack() noexcept
{
    char path[] = "/tmp/ludus-installed-packs-XXXXXX";
    if (::mkdtemp(path) == nullptr)
    {
        return false;
    }
    const Scratch scratch(path);
    const std::string first = scratch.Root + "/first";
    const std::string second = scratch.Root + "/second";
    const std::string village = scratch.Root + "/village";
    std::error_code error;
    if (std::filesystem::create_directory(first, error) == false ||
        std::filesystem::create_directory(village, error) == false || ExerciseInstalledKit(village) == false ||
        std::filesystem::create_directory(second, error) == false)
    {
        return false;
    }
    content::Digest firstLock{};
    content::Digest secondLock{};
    content::Digest changedLock{};
    content::Digest pack{};
    content::Digest packAfterOverride{};
    content::Bytes before;
    content::Bytes after;
    if (TryInstall(first, MEADOW, false, firstLock, pack) == false ||
        TryInstall(second, MEADOW, false, secondLock, pack) == false || (firstLock == secondLock) == false ||
        ReadLock(second, before) == false)
    {
        return false;
    }
    content::Bytes credits;
    constexpr usize MAX_CREDITS_BYTES = usize{1} << 16;
    if (content::ReadFile(first, "environment-packs/credits/CREDITS.txt", MAX_CREDITS_BYTES, credits) !=
            content::Status::Ok ||
        credits.String().find(MEADOW) == std::string_view::npos)
    {
        return false;
    }
    return TryWriteOverride(first) == true && TryInstall(first, MEADOW, true, changedLock, packAfterOverride) == true &&
           (changedLock == firstLock) == false && packAfterOverride == pack && ReadLock(second, after) == true &&
           before.String() == after.String();
}
