#include "device_package.h"

#include "package_files.h"

#include <ludus/content/render_graph_format/runtime_package.h>
#include <ludus/content/scene_format/limits.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/hash/sha256.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <initializer_list>
#include <span>

namespace ludus::device_player
{
using namespace foundation;
using parsing::JsonArrayReader;
using parsing::JsonValue;
namespace
{
// The producer's bounds (device_package.py). A package beyond them was not made by `ludus device prepare`.
constexpr usize MAX_MANIFEST_BYTES = usize{4} * 1024 * 1024;
constexpr usize MAX_MANIFEST_WORKSPACE_BYTES = usize{128} * 1024 * 1024;
constexpr usize MAX_LIBRARY_BYTES = usize{8} * 1024 * 1024;
constexpr usize MAX_PAYLOADS = 8192;
constexpr usize MAX_SHADERS = 1024;
constexpr uint32 MAX_DRAWABLE_EXTENT = 16384;
constexpr float64 MAX_COORDINATE = 1.0e7;
constexpr usize HASH_CHUNK_BYTES = usize{1024} * 1024;
constexpr usize VECTOR_COMPONENTS = 3;
/// Each inventory entry holds path, bytes and sha256.
constexpr usize PAYLOAD_FIELDS = 3;
constexpr usize HEX_DIGITS_PER_BYTE = 2;
constexpr uint8 NIBBLE_BITS = 4;
constexpr uint8 NIBBLE_MASK = 0xf;
constexpr uint8 FIRST_HEX_LETTER_VALUE = 10;
constexpr uint32 DECIMAL_BASE = 10;
constexpr uint32 MAX_VERSION_PART = 1000;
constexpr float64 MIN_VIEW_LENGTH_SQUARED = 1.0e-12;
constexpr std::string_view SELECT_RASTER =
    "Select a raster configuration of the graph in the Editor, then prepare and deploy the demo again.";
constexpr std::string_view PREPARE_AGAIN = " Prepare the demo again in the Editor and deploy it.";
constexpr std::string_view RASTER_OPERATION = "Raster";

/// A target as its manifest names it, and the system its people know it by.
struct TargetDescription final
{
    PackageTarget Target = PackageTarget::IpadosMetal;
    std::string_view Id;
    std::string_view Backend;
    std::string_view System;
};
constexpr usize TARGET_COUNT = 2;
constexpr StaticArray<TargetDescription, TARGET_COUNT> TARGETS{
    {
        {PackageTarget::IpadosMetal, "ipados-metal", "Metal", "iPadOS"},
        {PackageTarget::AndroidVulkan, "android-vulkan", "Vulkan", "Android"},
    },
};

[[nodiscard]] const TargetDescription& DescribeTarget(PackageTarget target) noexcept
{
    return TARGETS[static_cast<usize>(target)];
}

PackageStatus
Reject(PackageProblem& outProblem, PackageStatus status, std::initializer_list<std::string_view> parts) noexcept
{
    outProblem.Status = status;
    outProblem.Message.Clear();
    if (outProblem.Message.TryAppendMany({parts.begin(), parts.size()}) != StringStatus::Ok)
    {
        // The status alone still names the failure; the host shows its description.
        outProblem.Message.Clear();
    }
    return status;
}

PackageStatus RejectMemory(PackageProblem& outProblem) noexcept
{
    return Reject(outProblem,
                  PackageStatus::OutOfMemory,
                  {"This device ran out of memory while opening the demo. Close other apps and open it again."});
}

[[nodiscard]] std::string_view GetString(JsonValue value) noexcept
{
    std::string_view text;
    return value.String(text) == true ? text : std::string_view{};
}

[[nodiscard]] bool TryReadNibble(char character, uint8& outValue) noexcept
{
    if (character >= '0' && character <= '9')
    {
        outValue = static_cast<uint8>(character - '0');
        return true;
    }
    if (character >= 'a' && character <= 'f')
    {
        outValue = static_cast<uint8>(character - 'a' + FIRST_HEX_LETTER_VALUE);
        return true;
    }
    return false;
}

[[nodiscard]] bool TryReadDigest(std::string_view text, Sha256Digest& outDigest) noexcept
{
    if (text.size() != PACKAGE_DIGEST_CHARACTERS)
    {
        return false;
    }
    Sha256Digest digest;
    for (usize i = 0; i < SHA256_DIGEST_BYTES; ++i)
    {
        uint8 high = 0;
        uint8 low = 0;
        if (TryReadNibble(text[i * HEX_DIGITS_PER_BYTE], high) == false ||
            TryReadNibble(text[i * HEX_DIGITS_PER_BYTE + 1], low) == false)
        {
            return false;
        }
        digest.Bytes[i] = static_cast<uint8>((high << NIBBLE_BITS) | low);
    }
    outDigest = digest;
    return true;
}

[[nodiscard]] bool IsDigest(std::string_view text) noexcept
{
    Sha256Digest digest;
    return TryReadDigest(text, digest);
}

[[nodiscard]] StaticString<PACKAGE_DIGEST_CHARACTERS> WriteDigest(BorrowedView<const uint8> bytes) noexcept
{
    constexpr std::string_view DIGITS = "0123456789abcdef";
    StaticString<PACKAGE_DIGEST_CHARACTERS> text;
    for (const uint8 byte : bytes)
    {
        static_cast<void>(text.TryAppend(DIGITS.substr(byte >> NIBBLE_BITS, 1)));
        static_cast<void>(text.TryAppend(DIGITS.substr(byte & NIBBLE_MASK, 1)));
    }
    return text;
}

[[nodiscard]] bool IsDigestOf(std::string_view text, BorrowedView<const uint8> bytes) noexcept
{
    const StaticString<PACKAGE_DIGEST_CHARACTERS> written = WriteDigest(bytes);
    return written.GetView() == text;
}

[[nodiscard]] bool TryReadVersionPart(std::string_view& inoutText, uint32& outValue) noexcept
{
    uint32 value = 0;
    usize count = 0;
    while (count < inoutText.size() && inoutText[count] >= '0' && inoutText[count] <= '9')
    {
        value = value * DECIMAL_BASE + static_cast<uint32>(inoutText[count] - '0');
        if (value > MAX_VERSION_PART)
        {
            return false;
        }
        ++count;
    }
    inoutText = inoutText.substr(count);
    outValue = value;
    return count != 0;
}

struct SystemVersion final
{
    uint32 Major = 0;
    uint32 Minor = 0;
};

[[nodiscard]] bool TryReadVersion(std::string_view text, SystemVersion& outVersion) noexcept
{
    SystemVersion version;
    if (TryReadVersionPart(text, version.Major) == false || text.starts_with('.') == false)
    {
        return false;
    }
    text = text.substr(1);
    if (TryReadVersionPart(text, version.Minor) == false || text.empty() == false)
    {
        return false;
    }
    outVersion = version;
    return true;
}

[[nodiscard]] bool TryReadVector(JsonValue value, math::Vector3& outVector) noexcept
{
    StaticArray<float32, VECTOR_COMPONENTS> components{};
    if (value.Array() == false || value.Count() != components.GetSize())
    {
        return false;
    }
    for (usize i = 0; i < components.GetSize(); ++i)
    {
        float64 number = 0;
        if (value.At(i).Number(number) == false || (math::Abs(number) <= MAX_COORDINATE) == false)
        {
            return false;
        }
        components[i] = static_cast<float32>(number);
    }
    outVector = {components[0], components[1], components[2]};
    return true;
}

[[nodiscard]] bool TryReadExtent(JsonValue value, uint32& outExtent) noexcept
{
    uint64 number = 0;
    if (value.Integer(number) == false || number == 0 || number > MAX_DRAWABLE_EXTENT)
    {
        return false;
    }
    outExtent = static_cast<uint32>(number);
    return true;
}

/// Read a whole file of at most maxBytes, reporting the reason only as a status.
[[nodiscard]] PackageStatus TryReadFile(const filesystem::Directory& directory,
                                        std::string_view path,
                                        usize maxBytes,
                                        Array<uint8>& outBytes) noexcept
{
    filesystem::File file;
    const filesystem::Result opened = directory.OpenRead(path, file);
    if (opened.Succeeded() == false)
    {
        return opened.Code == filesystem::Status::OutOfMemory ? PackageStatus::OutOfMemory : PackageStatus::Missing;
    }
    if (file.Size() > maxBytes)
    {
        return PackageStatus::CapacityExceeded;
    }
    Array<uint8> bytes;
    if (bytes.TryResize(static_cast<usize>(file.Size())) == false)
    {
        return PackageStatus::OutOfMemory;
    }
    for (usize offset = 0; offset < bytes.GetSize();)
    {
        const usize remaining = bytes.GetSize() - offset;
        const usize count = remaining < HASH_CHUNK_BYTES ? remaining : HASH_CHUNK_BYTES;
        const filesystem::ReadResult read = file.ReadAt(offset, {bytes.GetData() + offset, count});
        if (read.Outcome.Succeeded() == false || read.BytesRead != count)
        {
            return PackageStatus::Damaged;
        }
        offset += count;
    }
    outBytes = Move(bytes);
    return PackageStatus::Ok;
}
} // namespace

std::string_view DescribePackageStatus(PackageStatus status) noexcept
{
    switch (status)
    {
        case PackageStatus::Ok:
            return "ok";
        case PackageStatus::Missing:
            return "missing";
        case PackageStatus::Malformed:
            return "malformed";
        case PackageStatus::UnsupportedVersion:
            return "unsupported-version";
        case PackageStatus::UnsupportedTarget:
            return "unsupported-target";
        case PackageStatus::UnsupportedOperation:
            return "unsupported-operation";
        case PackageStatus::Damaged:
            return "damaged";
        case PackageStatus::Mismatched:
            return "mismatched";
        case PackageStatus::CapacityExceeded:
            return "capacity-exceeded";
        case PackageStatus::OutOfMemory:
            return "out-of-memory";
    }
    return "unknown";
}

bool DevicePackage::Load(std::string_view directory, const PackageHost& host, PackageProblem& outProblem) noexcept
{
    LUDUS_ASSERT(mIdentity.IsEmpty() == true);
    if (mDirectory.Open(directory).Succeeded() == false)
    {
        static_cast<void>(
            Reject(outProblem,
                   PackageStatus::Missing,
                   {"This app contains no demo. Use Play on Device in the Editor to prepare and deploy one."}));
        return false;
    }
    PackageStatus status = readManifest(outProblem);
    if (status == PackageStatus::Ok && host.ExpectedIdentity.empty() == false &&
        host.ExpectedIdentity != mIdentity.GetView())
    {
        status = Reject(outProblem,
                        PackageStatus::Mismatched,
                        {"The app was built for another demo than the one it contains.", PREPARE_AGAIN});
    }
    status = status == PackageStatus::Ok ? checkTarget(host, outProblem) : status;
    status = status == PackageStatus::Ok ? readInventory(outProblem) : status;
    status = status == PackageStatus::Ok ? checkFiles(directory, outProblem) : status;
    status = status == PackageStatus::Ok ? readCamera(outProblem) : status;
    status = status == PackageStatus::Ok ? loadGraph(host, outProblem) : status;
    status = status == PackageStatus::Ok ? checkUnusedPayloads(outProblem) : status;
    status = status == PackageStatus::Ok ? loadWorld(outProblem) : status;
    if (status != PackageStatus::Ok)
    {
        mIdentity.Clear();
        return false;
    }
    outProblem.Status = PackageStatus::Ok;
    outProblem.Message.Clear();
    return true;
}

PackageStatus DevicePackage::readManifest(PackageProblem& outProblem) noexcept
{
    Array<uint8> bytes;
    const PackageStatus read = TryReadFile(mDirectory, PACKAGE_MANIFEST, MAX_MANIFEST_BYTES, bytes);
    if (read == PackageStatus::OutOfMemory)
    {
        return RejectMemory(outProblem);
    }
    if (read != PackageStatus::Ok)
    {
        return Reject(outProblem,
                      read == PackageStatus::CapacityExceeded ? read : PackageStatus::Missing,
                      {"The demo has no readable manifest.", PREPARE_AGAIN});
    }
    const parsing::JsonLimits limits
    {
        .MaxInputBytes = MAX_MANIFEST_BYTES,
        .MaxWorkspaceBytes = MAX_MANIFEST_WORKSPACE_BYTES,
        .MaxObjectMembers = parsing::MAX_JSON_OBJECT_MEMBERS,
    };
    parsing::ParseError error;
    const parsing::ParseStatus parsed =
        mDocument.Read({reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()}, error, limits);
    if (parsed != parsing::ParseStatus::Ok)
    {
        return Reject(outProblem, PackageStatus::Malformed, {"The demo manifest is unreadable.", PREPARE_AGAIN});
    }
    const JsonValue root = mDocument.Root();
    uint64 version = 0;
    if (GetString(root.Get("format")) != PACKAGE_FORMAT || root.Get("version").Integer(version) == false)
    {
        return Reject(outProblem,
                      PackageStatus::UnsupportedVersion,
                      {"This is not a Play on Device package.", PREPARE_AGAIN});
    }
    if (version != PACKAGE_VERSION)
    {
        return Reject(outProblem,
                      PackageStatus::UnsupportedVersion,
                      {"This demo was prepared for another version of the player. Rebuild the player and the demo from "
                       "the same Ludus version, then deploy again."});
    }
    const Sha256Digest digest = ComputeSha256({bytes.GetData(), bytes.GetSize()});
    mIdentity = WriteDigest({digest.Bytes, SHA256_DIGEST_BYTES});
    return PackageStatus::Ok;
}

PackageStatus DevicePackage::checkTarget(const PackageHost& host, PackageProblem& outProblem) noexcept
{
    const JsonValue target = mDocument.Root().Get("target");
    const std::string_view name = GetString(target.Get("id"));
    bool isKnown = false;
    for (const TargetDescription& known : TARGETS)
    {
        if (known.Id == name && known.Backend == GetString(target.Get("backend")))
        {
            mTarget = known.Target;
            isKnown = true;
        }
    }
    const TargetDescription& supported = DescribeTarget(host.Target);
    if (isKnown == false || (host.Shaders == ShaderSource::DevicePrograms && mTarget != host.Target))
    {
        return Reject(outProblem,
                      PackageStatus::UnsupportedTarget,
                      {"This demo was prepared for ",
                       name.empty() == true ? std::string_view{"an unknown target"} : name,
                       ", which this player cannot run. Prepare it for ",
                       supported.Id,
                       " and deploy it."});
    }
    SystemVersion required;
    const std::string_view minimum = GetString(target.Get("minimum_os"));
    if (TryReadVersion(minimum, required) == false)
    {
        return Reject(outProblem,
                      PackageStatus::Malformed,
                      {"The demo names no minimum system version.", PREPARE_AGAIN});
    }
    if (host.Shaders == ShaderSource::DevicePrograms &&
        (host.OsMajor < required.Major || (host.OsMajor == required.Major && host.OsMinor < required.Minor)))
    {
        return Reject(outProblem,
                      PackageStatus::UnsupportedTarget,
                      {"This demo needs ",
                       supported.System,
                       " ",
                       minimum,
                       " or later. Update this device, or deploy the demo to another one."});
    }
    const JsonValue passes = mDocument.Root().Get("graph").Get("passes");
    if (passes.Array() == false || passes.Count() == 0)
    {
        return Reject(outProblem, PackageStatus::Malformed, {"The demo lists no render passes.", PREPARE_AGAIN});
    }
    JsonArrayReader reader{passes};
    for (JsonValue pass = reader.ReadNext(); pass.Valid() == true; pass = reader.ReadNext())
    {
        const std::string_view kind = GetString(pass.Get("kind"));
        if (kind != RASTER_OPERATION)
        {
            return Reject(outProblem,
                          PackageStatus::UnsupportedOperation,
                          {"The node ",
                           GetString(pass.Get("node")),
                           " is a ",
                           kind,
                           " pass, which this player cannot run yet. ",
                           SELECT_RASTER});
        }
    }
    return PackageStatus::Ok;
}

PackageStatus DevicePackage::readInventory(PackageProblem& outProblem) noexcept
{
    const JsonValue payloads = mDocument.Root().Get("payloads");
    if (payloads.Array() == false || payloads.Count() == 0 || payloads.Count() > MAX_PAYLOADS)
    {
        return Reject(outProblem,
                      PackageStatus::Malformed,
                      {"The demo's file list is missing or too long.", PREPARE_AGAIN});
    }
    if (mPayloads.TryEnsureCapacity(payloads.Count()) == false)
    {
        return RejectMemory(outProblem);
    }
    JsonArrayReader reader{payloads};
    for (JsonValue value = reader.ReadNext(); value.Valid() == true; value = reader.ReadNext())
    {
        uint64 bytes = 0;
        Payload payload{ .Path = GetString(value.Get("path")), .Digest = GetString(value.Get("sha256")) };
        if (value.MemberCount() != PAYLOAD_FIELDS || value.Get("bytes").Integer(bytes) == false ||
            filesystem::ValidPath(payload.Path) == false || payload.Path == PACKAGE_MANIFEST ||
            IsDigest(payload.Digest) == false || findPayloadOrNull(payload.Path) != nullptr)
        {
            return Reject(outProblem, PackageStatus::Malformed, {"The demo's file list is malformed.", PREPARE_AGAIN});
        }
        if (bytes > content::scene_format::MAX_ASSEMBLED_BUNDLE_BYTES)
        {
            return Reject(outProblem,
                          PackageStatus::CapacityExceeded,
                          {"The demo file ",
                           payload.Path,
                           " is larger than this player reads. Shorten that shader and prepare the demo again."});
        }
        payload.Bytes = static_cast<usize>(bytes);
        if (mPayloads.TryAdd(payload) == false)
        {
            return RejectMemory(outProblem);
        }
    }
    return PackageStatus::Ok;
}

PackageStatus DevicePackage::checkFiles(std::string_view directory, PackageProblem& outProblem) noexcept
{
    Array<String> paths;
    const ListStatus listed = ListPackageFiles(directory, 2 * MAX_PAYLOADS, paths);
    if (listed == ListStatus::OutOfMemory)
    {
        return RejectMemory(outProblem);
    }
    if (listed != ListStatus::Ok)
    {
        return Reject(outProblem,
                      PackageStatus::Damaged,
                      {"The demo's files cannot be listed, or one of them is a link.", PREPARE_AGAIN});
    }
    for (const String& path : paths)
    {
        if (path.GetView() == PACKAGE_MANIFEST)
        {
            continue;
        }
        Payload* payloadOrNull = findPayloadOrNull(path.GetView());
        if (payloadOrNull == nullptr)
        {
            return Reject(outProblem,
                          PackageStatus::Damaged,
                          {"The demo contains ", path.GetView(), ", which its manifest does not list.", PREPARE_AGAIN});
        }
        payloadOrNull->IsPresent = true;
    }
    for (const Payload& payload : mPayloads)
    {
        if (payload.IsPresent == false)
        {
            return Reject(outProblem,
                          PackageStatus::Damaged,
                          {"The demo file ", payload.Path, " is missing.", PREPARE_AGAIN});
        }
    }
    return PackageStatus::Ok;
}

PackageStatus DevicePackage::readCamera(PackageProblem& outProblem) noexcept
{
    const JsonValue camera = mDocument.Root().Get("camera");
    const JsonValue drawable = camera.Get("drawable");
    float64 fov = 0;
    PackageCamera value;
    const bool isRead =
        TryReadVector(camera.Get("eye"), value.EyeWorld) == true &&
        TryReadVector(camera.Get("target"), value.TargetWorld) == true &&
        TryReadVector(camera.Get("up"), value.UpWorld) == true && camera.Get("vertical_fov").Number(fov) == true &&
        fov > 0 && fov < math::kPi && drawable.Array() == true && drawable.Count() == 2 &&
        TryReadExtent(drawable.At(0), value.Width) == true && TryReadExtent(drawable.At(1), value.Height) == true;
    if (isRead == false)
    {
        return Reject(outProblem,
                      PackageStatus::Malformed,
                      {"The demo's captured camera is incomplete.", PREPARE_AGAIN});
    }
    if (GetString(camera.Get("projection")) != "perspective" || GetString(camera.Get("aspect_policy")) != "fit")
    {
        return Reject(outProblem,
                      PackageStatus::UnsupportedVersion,
                      {"The demo's camera uses a projection this player does not know.", PREPARE_AGAIN});
    }
    const math::Vector3 forward = value.TargetWorld - value.EyeWorld;
    const math::Vector3 right = math::Cross(forward, value.UpWorld);
    if (static_cast<float64>(math::Dot(forward, forward)) <= MIN_VIEW_LENGTH_SQUARED ||
        static_cast<float64>(math::Dot(right, right)) <= MIN_VIEW_LENGTH_SQUARED)
    {
        return Reject(outProblem,
                      PackageStatus::Malformed,
                      {"The demo's captured camera has no direction.", PREPARE_AGAIN});
    }
    value.VerticalFov = static_cast<float32>(fov);
    mCamera = value;
    return PackageStatus::Ok;
}

DevicePackage::Payload* DevicePackage::findPayloadOrNull(std::string_view path) noexcept
{
    for (Payload& payload : mPayloads)
    {
        if (payload.Path == path)
        {
            return &payload;
        }
    }
    return nullptr;
}

PackageStatus DevicePackage::readPayload(const PayloadReference& reference,
                                         Array<uint8>& outBytes,
                                         PackageProblem& outProblem) noexcept
{
    const Payload* payloadOrNull = findPayloadOrNull(reference.Path);
    if (payloadOrNull == nullptr)
    {
        return Reject(outProblem,
                      PackageStatus::Malformed,
                      {"The demo manifest refers to a file it does not list.", PREPARE_AGAIN});
    }
    if (payloadOrNull->Digest != reference.Digest)
    {
        return Reject(outProblem,
                      PackageStatus::Mismatched,
                      {"The demo file ", reference.Path, " belongs to another demo.", PREPARE_AGAIN});
    }
    Array<uint8> bytes;
    const PackageStatus read = TryReadFile(mDirectory, reference.Path, payloadOrNull->Bytes, bytes);
    if (read == PackageStatus::OutOfMemory)
    {
        return RejectMemory(outProblem);
    }
    const Sha256Digest computed = ComputeSha256({bytes.GetData(), bytes.GetSize()});
    if (read != PackageStatus::Ok || bytes.GetSize() != payloadOrNull->Bytes ||
        IsDigestOf(reference.Digest, {computed.Bytes, SHA256_DIGEST_BYTES}) == false)
    {
        return Reject(outProblem,
                      PackageStatus::Damaged,
                      {"The demo file ", reference.Path, " is damaged.", PREPARE_AGAIN});
    }
    outBytes = Move(bytes);
    return PackageStatus::Ok;
}

PackageStatus DevicePackage::loadGraph(const PackageHost& host, PackageProblem& outProblem) noexcept
{
    const JsonValue graph = mDocument.Root().Get("graph");
    Array<uint8> bytes;
    const PackageStatus read =
        readPayload({GetString(graph.Get("runtime")), GetString(graph.Get("runtime_sha256"))}, bytes, outProblem);
    if (read != PackageStatus::Ok)
    {
        return read;
    }
    switch (mGraph.Decode({bytes.GetData(), bytes.GetSize()}))
    {
        case graphics::renderer::RenderGraphPackageStatus::Ready:
            break;
        case graphics::renderer::RenderGraphPackageStatus::OutOfMemory:
            return RejectMemory(outProblem);
        case graphics::renderer::RenderGraphPackageStatus::UnsupportedVersion:
            return Reject(
                outProblem,
                PackageStatus::UnsupportedVersion,
                {"The demo's render graph was cooked for another version of the player. Rebuild the player and the "
                 "demo from the same Ludus version, then deploy again."});
        default:
            return Reject(outProblem,
                          PackageStatus::Malformed,
                          {"The demo's render graph is malformed.", PREPARE_AGAIN});
    }
    if (IsDigestOf(GetGeneration(), mGraph.GetGenerationIdentity()) == false ||
        IsDigestOf(GetString(graph.Get("interface_identity")), mGraph.GetInterfaceIdentity()) == false)
    {
        return Reject(outProblem,
                      PackageStatus::Mismatched,
                      {"The demo's render graph is not the one its manifest names.", PREPARE_AGAIN});
    }
    if (mTarget == PackageTarget::AndroidVulkan)
    {
        return checkSpirvModules(outProblem);
    }
    const PackageStatus loaded = loadLibraries(outProblem);
    return loaded != PackageStatus::Ok || host.Shaders == ShaderSource::RuntimeSource ? loaded
                                                                                      : useMetalLibraries(outProblem);
}

PackageStatus DevicePackage::checkSpirvModules(PackageProblem& outProblem) noexcept
{
    // Preparation admitted these modules for the device. The generation must carry them and nothing else.
    const JsonValue shaders = mDocument.Root().Get("shaders");
    if (shaders.Array() == false || shaders.Count() == 0 || shaders.Count() > MAX_SHADERS)
    {
        return Reject(outProblem,
                      PackageStatus::Malformed,
                      {"The demo's shader list is missing or too long.", PREPARE_AGAIN});
    }
    Array<graphics::renderer::RenderGraphSpirvModule> modules;
    JsonArrayReader reader{shaders};
    for (JsonValue shader = reader.ReadNext(); shader.Valid() == true; shader = reader.ReadNext())
    {
        graphics::renderer::RenderGraphSpirvModule module;
        module.EntryName = GetString(shader.Get("entry"));
        if (TryReadDigest(GetString(shader.Get("spirv_sha256")), module.Sha256) == false)
        {
            return Reject(outProblem,
                          PackageStatus::Malformed,
                          {"The demo's shader list is malformed.", PREPARE_AGAIN});
        }
        if (modules.TryAdd(module) == false)
        {
            return RejectMemory(outProblem);
        }
    }
    if (mGraph.HasOnlySpirvModules({modules.GetData(), modules.GetSize()}) == false)
    {
        return Reject(outProblem,
                      PackageStatus::Mismatched,
                      {"The demo's compiled shaders do not match its render graph.", PREPARE_AGAIN});
    }
    return PackageStatus::Ok;
}

PackageStatus DevicePackage::useMetalLibraries(PackageProblem& outProblem) noexcept
{
    Array<graphics::renderer::RenderGraphMetalLibrary> table;
    const JsonValue shaders = mDocument.Root().Get("shaders");
    JsonArrayReader reader{shaders};
    for (JsonValue shader = reader.ReadNext(); shader.Valid() == true; shader = reader.ReadNext())
    {
        graphics::renderer::RenderGraphMetalLibrary record;
        record.EntryName = GetString(shader.Get("entry"));
        if (TryReadDigest(GetString(shader.Get("msl_sha256")), record.SourceSha256) == false)
        {
            return Reject(outProblem,
                          PackageStatus::Malformed,
                          {"The demo's shader list is malformed.", PREPARE_AGAIN});
        }
        for (const Library& library : mLibraries)
        {
            if (library.Path == GetString(shader.Get("library")))
            {
                record.Bytes = {library.Bytes.GetData(), library.Bytes.GetSize()};
            }
        }
        if (table.TryAdd(record) == false)
        {
            return RejectMemory(outProblem);
        }
    }
    if (mGraph.UseMetalLibraries({table.GetData(), table.GetSize()}) == false)
    {
        return Reject(outProblem,
                      PackageStatus::Mismatched,
                      {"The demo's compiled shaders do not match its render graph.", PREPARE_AGAIN});
    }
    return PackageStatus::Ok;
}

PackageStatus DevicePackage::loadLibraries(PackageProblem& outProblem) noexcept
{
    const JsonValue shaders = mDocument.Root().Get("shaders");
    if (shaders.Array() == false || shaders.Count() == 0 || shaders.Count() > MAX_SHADERS)
    {
        return Reject(outProblem,
                      PackageStatus::Malformed,
                      {"The demo's shader list is missing or too long.", PREPARE_AGAIN});
    }
    // UseMetalLibraries borrows each library, so the array may not move them again after this loop.
    if (mLibraries.TryEnsureCapacity(shaders.Count()) == false)
    {
        return RejectMemory(outProblem);
    }
    JsonArrayReader reader{shaders};
    for (JsonValue shader = reader.ReadNext(); shader.Valid() == true; shader = reader.ReadNext())
    {
        const std::string_view path = GetString(shader.Get("library"));
        const std::string_view digest = GetString(shader.Get("library_sha256"));
        bool isLoaded = false;
        for (const Library& library : mLibraries)
        {
            isLoaded |= library.Path == path;
        }
        const Payload* payloadOrNull = findPayloadOrNull(path);
        if (isLoaded == true && payloadOrNull != nullptr && payloadOrNull->Digest == digest)
        {
            continue;
        }
        if (payloadOrNull != nullptr && payloadOrNull->Bytes > MAX_LIBRARY_BYTES)
        {
            return Reject(outProblem,
                          PackageStatus::CapacityExceeded,
                          {"The demo's shader library ",
                           path,
                           " is larger than this player reads. Shorten that shader and prepare the demo again."});
        }
        Library library{ .Path = path, .Bytes = {} };
        const PackageStatus read = readPayload({path, digest}, library.Bytes, outProblem);
        if (read != PackageStatus::Ok)
        {
            return read;
        }
        if (mLibraries.TryAdd(Move(library)) == false)
        {
            return RejectMemory(outProblem);
        }
    }
    return PackageStatus::Ok;
}

PackageStatus DevicePackage::checkUnusedPayloads(PackageProblem& outProblem) noexcept
{
    // Loading compares the World, the graph and every library with the inventory. Compare the rest here, so an altered
    // file never passes merely because nothing draws from it.
    const std::string_view scene = GetString(mDocument.Root().Get("world").Get("scene"));
    const std::string_view runtime = GetString(mDocument.Root().Get("graph").Get("runtime"));
    for (const Payload& payload : mPayloads)
    {
        bool isChecked = payload.Path == scene || payload.Path == runtime;
        for (const Library& library : mLibraries)
        {
            isChecked |= library.Path == payload.Path;
        }
        Array<uint8> bytes;
        const PackageStatus read =
            isChecked == true ? PackageStatus::Ok : readPayload({payload.Path, payload.Digest}, bytes, outProblem);
        if (read != PackageStatus::Ok)
        {
            return read;
        }
    }
    return PackageStatus::Ok;
}

PackageStatus DevicePackage::loadWorld(PackageProblem& outProblem) noexcept
{
    const JsonValue world = mDocument.Root().Get("world");
    Array<uint8> bytes;
    const PackageStatus read =
        readPayload({GetString(world.Get("scene")), GetString(world.Get("scene_sha256"))}, bytes, outProblem);
    if (read != PackageStatus::Ok)
    {
        return read;
    }
    const resources::Status decoded = resources::SceneDefinition::Decode(bytes.GetData(), bytes.GetSize(), mScene);
    if (decoded == resources::Status::OutOfMemory)
    {
        return RejectMemory(outProblem);
    }
    if (decoded != resources::Status::Ok)
    {
        return Reject(outProblem, PackageStatus::Malformed, {"The demo's World cannot be read.", PREPARE_AGAIN});
    }
    return PackageStatus::Ok;
}

std::string_view DevicePackage::GetIdentity() const noexcept
{
    return mIdentity.GetView();
}
std::string_view DevicePackage::GetWorldPath() const noexcept
{
    return GetString(mDocument.Root().Get("world").Get("path"));
}
std::string_view DevicePackage::GetGraphPath() const noexcept
{
    return GetString(mDocument.Root().Get("graph").Get("manifest"));
}
std::string_view DevicePackage::GetConfiguration() const noexcept
{
    return GetString(mDocument.Root().Get("graph").Get("configuration"));
}
std::string_view DevicePackage::GetGeneration() const noexcept
{
    return GetString(mDocument.Root().Get("graph").Get("generation"));
}
const PackageCamera& DevicePackage::GetCamera() const noexcept
{
    return mCamera;
}
const resources::SceneDefinition& DevicePackage::GetScene() const noexcept
{
    return mScene;
}
const graphics::renderer::RenderGraphPackage& DevicePackage::GetGraph() const noexcept
{
    return mGraph;
}
} // namespace ludus::device_player
