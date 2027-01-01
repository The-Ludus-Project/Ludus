#include "device_package.h"

#include <ludus/foundation/hash/sha256.hpp>

#include "test_files.hpp"

#include <catch2/catch_test_macros.hpp>
#include <span>

#include <sys/stat.h>
#include <unistd.h>

using namespace ludus;
using namespace ludus::device_player;
using namespace ludus::foundation;
namespace
{
/// The parts of a manifest that the cases change. Everything before the graph and World decoders is checked here; the
/// real packages in scripts/python/test_render_graph_device_package.py cover those decoders.
struct ManifestParts final
{
    std::string_view Version = "1";
    std::string_view Target = R"({"id":"ipados-metal","backend":"Metal","minimum_os":"17.0"})";
    std::string_view Pass = "Raster";
    std::string_view Camera =
        R"({"eye":[3,2,4],"target":[0,0,0],"up":[0,1,0],"vertical_fov":0.9,"projection":"perspective",)"
        R"("drawable":[1640,1180],"aspect_policy":"fit"})";
};

String Hash(std::string_view bytes)
{
    constexpr std::string_view DIGITS = "0123456789abcdef";
    constexpr uint8 NIBBLE_BITS = 4;
    constexpr uint8 NIBBLE_MASK = 0xf;
    const Sha256Digest digest = ComputeSha256({reinterpret_cast<const uint8*>(bytes.data()), bytes.size()});
    String text;
    for (const uint8 byte : digest.Bytes)
    {
        REQUIRE(text.TryAppend(DIGITS.substr(byte >> NIBBLE_BITS, 1)) == StringStatus::Ok);
        REQUIRE(text.TryAppend(DIGITS.substr(byte & NIBBLE_MASK, 1)) == StringStatus::Ok);
    }
    return text;
}

String Join(std::initializer_list<std::string_view> parts)
{
    String text;
    REQUIRE(text.TryAppendMany({parts.begin(), parts.size()}) == StringStatus::Ok);
    return text;
}

class Fixture final
{
public:
    Fixture()
    {
        REQUIRE(test_support::CreateScratchDirectory("ludus-device-package", mRoot));
        const String graph = getPath("graph");
        REQUIRE(test_support::CreateDirectories(graph.GetView()));
        Write("graph/runtime.lurgrt", "graph");
        WriteManifest({});
    }
    ~Fixture()
    {
        static_cast<void>(test_support::RemoveTree(mRoot.GetView()));
    }
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a path then its contents, named at every call.
    void Write(std::string_view name, std::string_view text) const
    {
        const String path = getPath(name);
        REQUIRE(test_support::WriteFile(path.GetView(), {reinterpret_cast<const uint8*>(text.data()), text.size()}));
    }
    void WriteManifest(const ManifestParts& parts)
    {
        const String digest = Hash("graph");
        const String manifest = Join({R"({"format":"LudusDeviceDemo","version":)",
                                      parts.Version,
                                      R"(,"target":)",
                                      parts.Target,
                                      R"(,"graph":{"passes":[{"node":"Draw","kind":")",
                                      parts.Pass,
                                      R"("}],"runtime":"graph/runtime.lurgrt","runtime_sha256":")",
                                      digest.GetView(),
                                      R"("},"camera":)",
                                      parts.Camera,
                                      R"(,"payloads":[{"path":"graph/runtime.lurgrt","bytes":5,"sha256":")",
                                      digest.GetView(),
                                      R"("}]})"});
        Write(PACKAGE_MANIFEST, manifest.GetView());
        mIdentity = Hash(manifest.GetView());
    }
    [[nodiscard]] PackageProblem
    Load(uint32 major = 17, std::string_view expected = {}, PackageTarget target = PackageTarget::IpadosMetal) const
    {
        DevicePackage package;
        PackageProblem problem;
        const PackageHost host
        {
            .Target = target,
            .OsMajor = major,
            .Shaders = ShaderSource::DevicePrograms,
            .ExpectedIdentity = expected,
        };
        CHECK_FALSE(package.Load(mRoot.GetView(), host, problem));
        CHECK(package.GetIdentity().empty());
        // Every rejection tells the person holding the device what to do.
        CHECK_FALSE(problem.Message.IsEmpty());
        return problem;
    }
    [[nodiscard]] PackageStatus GetStatus() const
    {
        return Load().Status;
    }
    [[nodiscard]] String GetPath(std::string_view name) const
    {
        return getPath(name);
    }
    [[nodiscard]] std::string_view GetIdentity() const
    {
        return mIdentity.GetView();
    }

private:
    [[nodiscard]] String getPath(std::string_view name) const
    {
        return Join({mRoot.GetView(), "/", name});
    }

    String mRoot;
    String mIdentity;
};
} // namespace

TEST_CASE("An app without a readable demo says so", "[device-player][package]")
{
    Fixture fixture;
    DevicePackage package;
    PackageProblem problem;
    const String absent = fixture.GetPath("absent");
    CHECK_FALSE(package.Load(absent.GetView(), {}, problem));
    CHECK(problem.Status == PackageStatus::Missing);
    CHECK(problem.Message.GetView().find("contains no demo") != std::string_view::npos);
    const String manifest = fixture.GetPath(PACKAGE_MANIFEST);
    REQUIRE(test_support::RemoveFile(manifest.GetView()));
    CHECK(fixture.GetStatus() == PackageStatus::Missing);
}

TEST_CASE("Unknown formats and versions are never guessed", "[device-player][package]")
{
    Fixture fixture;
    fixture.WriteManifest({ .Version = "2" });
    CHECK(fixture.GetStatus() == PackageStatus::UnsupportedVersion);
    fixture.Write(PACKAGE_MANIFEST, R"({"format":"Other","version":1})");
    CHECK(fixture.GetStatus() == PackageStatus::UnsupportedVersion);
    fixture.Write(PACKAGE_MANIFEST, "{");
    CHECK(fixture.GetStatus() == PackageStatus::Malformed);
}

TEST_CASE("The package must match this device before anything is activated", "[device-player][package]")
{
    Fixture fixture;
    const PackageProblem old = fixture.Load(16);
    CHECK(old.Status == PackageStatus::UnsupportedTarget);
    CHECK(old.Message.GetView().find("iPadOS 17.0") != std::string_view::npos);
    fixture.WriteManifest({ .Target = R"({"id":"android-vulkan","backend":"Vulkan","minimum_os":"17.0"})" });
    const PackageProblem other = fixture.Load();
    CHECK(other.Status == PackageStatus::UnsupportedTarget);
    CHECK(other.Message.GetView().find("prepared for android-vulkan") != std::string_view::npos);
    CHECK(other.Message.GetView().find("Prepare it for ipados-metal") != std::string_view::npos);
    fixture.WriteManifest({ .Target = R"({"id":"ipados-metal","backend":"Metal","minimum_os":"17"})" });
    CHECK(fixture.GetStatus() == PackageStatus::Malformed);
    fixture.WriteManifest({ .Pass = "RayTrace" });
    const PackageProblem unsupported = fixture.Load();
    CHECK(unsupported.Status == PackageStatus::UnsupportedOperation);
    CHECK(unsupported.Message.GetView().find("Draw is a RayTrace pass") != std::string_view::npos);
}

TEST_CASE("The Android player admits only Vulkan demos for its system", "[device-player][package]")
{
    Fixture fixture;
    const PackageProblem metal = fixture.Load(17, {}, PackageTarget::AndroidVulkan);
    CHECK(metal.Status == PackageStatus::UnsupportedTarget);
    CHECK(metal.Message.GetView().find("Prepare it for android-vulkan") != std::string_view::npos);
    fixture.WriteManifest({ .Target = R"({"id":"android-vulkan","backend":"Vulkan","minimum_os":"10.0"})" });
    const PackageProblem old = fixture.Load(9, {}, PackageTarget::AndroidVulkan);
    CHECK(old.Status == PackageStatus::UnsupportedTarget);
    CHECK(old.Message.GetView().find("needs Android 10.0 or later") != std::string_view::npos);
    // A supported system passes this check, and the placeholder graph then fails to decode.
    CHECK(fixture.Load(10, {}, PackageTarget::AndroidVulkan).Status == PackageStatus::Malformed);
    // A name paired with another target's backend is not a target.
    fixture.WriteManifest({ .Target = R"({"id":"android-vulkan","backend":"Metal","minimum_os":"10.0"})" });
    CHECK(fixture.Load(10, {}, PackageTarget::AndroidVulkan).Status == PackageStatus::UnsupportedTarget);
}

TEST_CASE("An app refuses a demo other than the one it was deployed with", "[device-player][package]")
{
    Fixture fixture;
    const String another = Hash("another");
    CHECK(fixture.Load(17, another.GetView()).Status == PackageStatus::Mismatched);
    // The matching identity passes this check, and the placeholder graph then fails to decode.
    CHECK(fixture.Load(17, fixture.GetIdentity()).Status == PackageStatus::Malformed);
}

TEST_CASE("Missing, added, altered and linked files are damage", "[device-player][package]")
{
    Fixture fixture;
    fixture.Write("extra.bin", "x");
    const PackageProblem added = fixture.Load();
    CHECK(added.Status == PackageStatus::Damaged);
    CHECK(added.Message.GetView().find("extra.bin") != std::string_view::npos);
    const String extra = fixture.GetPath("extra.bin");
    REQUIRE(test_support::RemoveFile(extra.GetView()));
    SECTION("altered")
    {
        fixture.Write("graph/runtime.lurgrt", "grapH");
        CHECK(fixture.GetStatus() == PackageStatus::Damaged);
    }
    SECTION("resized")
    {
        fixture.Write("graph/runtime.lurgrt", "graph and more");
        CHECK(fixture.GetStatus() == PackageStatus::Damaged);
    }
    SECTION("missing")
    {
        const String runtime = fixture.GetPath("graph/runtime.lurgrt");
        REQUIRE(test_support::RemoveFile(runtime.GetView()));
        const PackageProblem missing = fixture.Load();
        CHECK(missing.Status == PackageStatus::Damaged);
        CHECK(missing.Message.GetView().find("graph/runtime.lurgrt is missing") != std::string_view::npos);
    }
    SECTION("link")
    {
        const String link = fixture.GetPath("graph/link");
        REQUIRE(symlink("runtime.lurgrt", link.GetData()) == 0);
        CHECK(fixture.GetStatus() == PackageStatus::Damaged);
    }
}

TEST_CASE("The captured camera must describe one view", "[device-player][package]")
{
    Fixture fixture;
    const auto check = [&fixture](std::string_view camera, PackageStatus expected) {
        fixture.WriteManifest({ .Camera = camera });
        CHECK(fixture.GetStatus() == expected);
    };
    check(R"({})", PackageStatus::Malformed);
    check(R"({"eye":[0,0,0],"target":[0,0,0],"up":[0,1,0],"vertical_fov":0.9,"projection":"perspective",)"
          R"("drawable":[4,3],"aspect_policy":"fit"})",
          PackageStatus::Malformed);
    check(R"({"eye":[0,5,0],"target":[0,0,0],"up":[0,1,0],"vertical_fov":0.9,"projection":"perspective",)"
          R"("drawable":[4,3],"aspect_policy":"fit"})",
          PackageStatus::Malformed);
    check(R"({"eye":[3,2,4],"target":[0,0,0],"up":[0,1,0],"vertical_fov":4,"projection":"perspective",)"
          R"("drawable":[4,3],"aspect_policy":"fit"})",
          PackageStatus::Malformed);
    check(R"({"eye":[3,2,4],"target":[0,0,0],"up":[0,1,0],"vertical_fov":0.9,"projection":"perspective",)"
          R"("drawable":[0,3],"aspect_policy":"fit"})",
          PackageStatus::Malformed);
    check(R"({"eye":[3,2,4],"target":[0,0,0],"up":[0,1,0],"vertical_fov":0.9,"projection":"orthographic",)"
          R"("drawable":[4,3],"aspect_policy":"fit"})",
          PackageStatus::UnsupportedVersion);
}
