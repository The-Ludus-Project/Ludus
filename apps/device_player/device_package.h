#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/filesystem/filesystem.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/foundation/strings/string.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/runtime/resources/scene.h>

#include <string_view>

// The device's reader for a prepared Play on Device package. `ludus device prepare` writes it
// (scripts/python/ludus_tools/device_package.py) and verify_package states the same rules for the desktop. The player
// admits a package here, before it creates a GPU device, and needs no project files, caches, tools or network.
// See docs/architecture/playable-world-workflow.md, "Play on Device".
namespace ludus::device_player
{
/// Manifest file of a package; the package identity is the SHA-256 of its bytes.
inline constexpr std::string_view PACKAGE_MANIFEST = "demo.json";
inline constexpr std::string_view PACKAGE_FORMAT = "LudusDeviceDemo";
inline constexpr foundation::uint64 PACKAGE_VERSION = 1;
/// Hexadecimal characters of one SHA-256 identity.
inline constexpr foundation::usize PACKAGE_DIGEST_CHARACTERS = 64;

/// A target `ludus device prepare` supports. Other targets need their own player and evidence.
enum class PackageTarget : foundation::uint8
{
    IpadosMetal,   ///< "ipados-metal": iPadOS, with Metal libraries compiled on the Mac.
    AndroidVulkan, ///< "android-vulkan": Android, with the SPIR-V of the graph's runtime generation.
};

enum class PackageStatus : foundation::uint8
{
    Ok,
    Missing,              ///< No package, or its manifest cannot be read.
    Malformed,            ///< The manifest breaks the format's schema or references.
    UnsupportedVersion,   ///< Another format or version; never guessed.
    UnsupportedTarget,    ///< Prepared for another platform, a newer OS or another graphics backend.
    UnsupportedOperation, ///< The graph needs a pass kind this player cannot run.
    Damaged,              ///< A file is missing, added, resized or altered.
    Mismatched,           ///< Parts of the package, or the package and the app, belong to different demos.
    CapacityExceeded,     ///< The package exceeds the player's reader limits.
    OutOfMemory,          ///< Storage could not be allocated.
};
/// A short, stable name of a status for launch records.
[[nodiscard]] std::string_view DescribePackageStatus(PackageStatus status) noexcept;

/// Where the graph's stages come from.
enum class ShaderSource : foundation::uint8
{
    /// What the target's device loads: the package's precompiled iPadOS libraries, or the SPIR-V modules that
    /// preparation admitted for Android. Every stage needs one.
    DevicePrograms,
    /// The same stages as the runtime generation stores them for this host's backend, whatever the package's target:
    /// desktop reference images and the iOS Simulator only.
    RuntimeSource,
};

/// What the launching host offers the package.
struct PackageHost final
{
    PackageTarget Target = PackageTarget::IpadosMetal; ///< Target this player runs; not compared for RuntimeSource.
    foundation::uint32 OsMajor = 0;                    ///< Running OS version; not compared for RuntimeSource.
    foundation::uint32 OsMinor = 0;
    ShaderSource Shaders = ShaderSource::DevicePrograms;
    /// Package identity the app was built with, or empty when no app names one.
    std::string_view ExpectedIdentity;
};

/// The captured viewport camera, in world units and radians.
struct PackageCamera final
{
    foundation::math::Vector3 EyeWorld;
    foundation::math::Vector3 TargetWorld;
    foundation::math::Vector3 UpWorld;
    foundation::float32 VerticalFov = 1;
    /// Captured drawable in pixels. The device fits this aspect inside its own drawable.
    foundation::uint32 Width = 1;
    foundation::uint32 Height = 1;
};

/// The outcome of a load, with a message for the person holding the device.
struct PackageProblem final
{
    PackageStatus Status = PackageStatus::Ok;
    /// What is wrong and the step that fixes it; empty for Ok or when storage ran out.
    foundation::String Message;
};

/// One admitted package. Immutable after Load, so a caller can load it on a worker and hand it to the GPU owner.
class DevicePackage final
{
public:
    /// Read, verify and decode the package in a trusted native directory. Checks the complete file inventory, every
    /// digest, the target and the passes before decoding the World and graph.
    /// @return False with outProblem; the package is then empty. Call once per object.
    [[nodiscard]] bool Load(std::string_view directory, const PackageHost& host, PackageProblem& outProblem) noexcept;
    /// SHA-256 of the manifest, in lowercase hexadecimal.
    [[nodiscard]] std::string_view GetIdentity() const noexcept;
    /// Project-relative World the demo captured.
    [[nodiscard]] std::string_view GetWorldPath() const noexcept;
    /// Project-relative build manifest, configuration and generation of the graph.
    [[nodiscard]] std::string_view GetGraphPath() const noexcept;
    [[nodiscard]] std::string_view GetConfiguration() const noexcept;
    [[nodiscard]] std::string_view GetGeneration() const noexcept;
    [[nodiscard]] const PackageCamera& GetCamera() const noexcept;
    /// The decoded World. Renderer inputs borrow it, so keep the package while they are used.
    [[nodiscard]] const resources::SceneDefinition& GetScene() const noexcept;
    /// The decoded graph. Its stages borrow this package's libraries.
    [[nodiscard]] const graphics::renderer::RenderGraphPackage& GetGraph() const noexcept;

private:
    struct Payload final
    {
        std::string_view Path;
        std::string_view Digest;
        foundation::usize Bytes = 0;
        bool IsPresent = false;
    };
    struct Library final
    {
        std::string_view Path;
        foundation::Array<foundation::uint8> Bytes;
    };
    [[nodiscard]] PackageStatus readManifest(PackageProblem& outProblem) noexcept;
    [[nodiscard]] PackageStatus readInventory(PackageProblem& outProblem) noexcept;
    [[nodiscard]] PackageStatus checkFiles(std::string_view directory, PackageProblem& outProblem) noexcept;
    [[nodiscard]] PackageStatus checkTarget(const PackageHost& host, PackageProblem& outProblem) noexcept;
    [[nodiscard]] PackageStatus readCamera(PackageProblem& outProblem) noexcept;
    [[nodiscard]] PackageStatus loadWorld(PackageProblem& outProblem) noexcept;
    [[nodiscard]] PackageStatus loadGraph(const PackageHost& host, PackageProblem& outProblem) noexcept;
    [[nodiscard]] PackageStatus useMetalLibraries(PackageProblem& outProblem) noexcept;
    [[nodiscard]] PackageStatus loadLibraries(PackageProblem& outProblem) noexcept;
    [[nodiscard]] PackageStatus checkSpirvModules(PackageProblem& outProblem) noexcept;
    [[nodiscard]] PackageStatus checkUnusedPayloads(PackageProblem& outProblem) noexcept;
    /// A payload as one manifest section names it.
    struct PayloadReference final
    {
        std::string_view Path;
        std::string_view Digest;
    };
    /// Read one payload whole and compare its size and digest with the inventory, whose digest must equal the
    /// reference's.
    [[nodiscard]] PackageStatus readPayload(const PayloadReference& reference,
                                            foundation::Array<foundation::uint8>& outBytes,
                                            PackageProblem& outProblem) noexcept;
    [[nodiscard]] Payload* findPayloadOrNull(std::string_view path) noexcept;

    foundation::filesystem::Directory mDirectory;
    foundation::parsing::JsonDocument mDocument;
    foundation::Array<Payload> mPayloads;
    foundation::Array<Library> mLibraries;
    foundation::StaticString<PACKAGE_DIGEST_CHARACTERS> mIdentity;
    PackageCamera mCamera;
    PackageTarget mTarget = PackageTarget::IpadosMetal;
    resources::SceneDefinition mScene;
    graphics::renderer::RenderGraphPackage mGraph;
};
} // namespace ludus::device_player
