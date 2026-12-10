#include "play_storage.hpp"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/filesystem/pack.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <bit>

#if LUDUS_MOBILE_PLAY_SAVE_CHECKPOINT
#    include "play_session.hpp"
#    include <signal.h>
#endif

namespace ludus::mobile
{
namespace
{
using filesystem::Result;
using filesystem::Status;
using foundation::BorrowedView;
using foundation::float32;
using foundation::uint32;
using foundation::uint8;
using foundation::usize;
using Word = uint32;

constexpr Word SCENE_SCHEMA = 1;
constexpr Word SAVE_SCHEMA = 1;
constexpr usize SAVE_BYTES = sizeof(Word) + sizeof(uint32);
constexpr uint32 SCENE_BLOCK_BYTES = 256;
constexpr usize SCENE_VERTEX_WORDS = 4;
constexpr usize SCENE_WORDS =
    2 + presentation::PLAY_VERTEX_CAPACITY * SCENE_VERTEX_WORDS + presentation::PLAY_TEXEL_COUNT;
constexpr usize SCENE_BYTES = SCENE_WORDS * sizeof(Word);
constexpr const char* SCENE_NAME = "route.scene";
constexpr foundation::uint64 ASSET_MOUNT = 1;
constexpr foundation::uint64 SAVE_MOUNT = 2;
constexpr foundation::uint64 CACHE_MOUNT = 3;

Result ReadExact(const filesystem::MountSnapshot& mounts,
                 filesystem::Root root,
                 const char* name,
                 BorrowedView<uint8> outBytes) noexcept
{
    filesystem::VirtualPath path;
    const Result key = path.Set(root, name);
    if (key.Succeeded() == false)
    {
        return key;
    }
    filesystem::VirtualFile file;
    const Result found = mounts.OpenRead(path, file).Outcome;
    if (found.Succeeded() == false)
    {
        return found;
    }
    if (file.Size() != outBytes.GetSize())
    {
        return {Status::CorruptData};
    }
    const filesystem::ReadResult read = file.ReadAt(0, {outBytes.GetDataOrNull(), outBytes.GetSize()});
    if (read.Outcome.Succeeded() == false)
    {
        return read.Outcome;
    }
    return read.BytesRead == outBytes.GetSize() ? Result{} : Result{Status::CorruptData};
}

struct SceneReader final
{
    foundation::core::StaticArray<uint8, SCENE_BYTES> Bytes{};
    usize Offset = 0;

    [[nodiscard]] Word ReadWord() noexcept
    {
        Word value = 0;
        LUDUS_REQUIRE(foundation::TryReadLittleEndian({Bytes.GetData() + Offset, Bytes.GetSize() - Offset}, value) ==
                      true);
        Offset += sizeof(Word);
        return value;
    }

    [[nodiscard]] float32 ReadFloat() noexcept
    {
        return std::bit_cast<float32>(ReadWord());
    }
};
} // namespace

Result PlayStorage::Mount(const filesystem::ProviderHandle& package, PlayRoots roots) noexcept
{
    const filesystem::PackLimits limits
    {
        .MaxPackBytes = MAX_PLAY_PACK_BYTES,
        .MaxIndexBytes = MAX_PLAY_PACK_BYTES,
        .MaxFileBytes = SCENE_BYTES,
        .MaxDecodedBytes = SCENE_BYTES,
        .MaxFiles = 1,
        .MaxBlocks = 1,
        .MaxBlockBytes = SCENE_BLOCK_BYTES,
    };
    filesystem::ProviderHandle assets;
    const Result packed = filesystem::CreatePackProvider(package, PLAY_PACK_NAME, limits, assets);
    if (packed.Succeeded() == false)
    {
        return packed;
    }
    filesystem::ProviderHandle user;
    const Result readable = filesystem::CreateDirectoryProvider(roots.SaveDirectory, user);
    if (readable.Succeeded() == false)
    {
        return readable;
    }
    filesystem::WriteDirectory writable;
    const Result saved = writable.Open(roots.SaveDirectory);
    if (saved.Succeeded() == false)
    {
        return saved;
    }

    constexpr usize MOUNT_COUNT = 3;
    foundation::core::StaticArray<filesystem::Mount, MOUNT_COUNT> mounts{};
    mounts[0] = {filesystem::Root::Assets, {}, 0, ASSET_MOUNT, assets};
    mounts[1] = {filesystem::Root::User, {}, 0, SAVE_MOUNT, user};
    usize mountCount = 2;
    if (roots.CacheDirectory.empty() == false)
    {
        filesystem::ProviderHandle cacheProvider;
        const Result cached = filesystem::CreateDirectoryProvider(roots.CacheDirectory, cacheProvider);
        if (cached.Succeeded() == false)
        {
            return cached;
        }
        mounts[mountCount++] = {filesystem::Root::Cache, {}, 0, CACHE_MOUNT, cacheProvider};
    }
    const Result result = filesystem::MountSnapshot::Create({mounts.GetData(), mountCount}, 1, mMounts);
    if (result.Succeeded() == true)
    {
        mSaves = foundation::Move(writable);
    }
    return result;
}

Result PlayStorage::LoadScene(PlayScene& outScene) const noexcept
{
    SceneReader reader;
    const Result result =
        ReadExact(mMounts, filesystem::Root::Assets, SCENE_NAME, {reader.Bytes.GetData(), SCENE_BYTES});
    if (result.Succeeded() == false)
    {
        return result;
    }
    if (reader.ReadWord() != SCENE_SCHEMA)
    {
        return {Status::Unsupported};
    }
    PlayScene scene;
    scene.CameraHeight = reader.ReadFloat();
    constexpr float32 MAX_CAMERA_HEIGHT = 100;
    if (foundation::math::IsFinite(scene.CameraHeight) == false || scene.CameraHeight < 1 ||
        scene.CameraHeight > MAX_CAMERA_HEIGHT)
    {
        return {Status::CorruptData};
    }
    for (presentation::PlayVertex& vertex : scene.Actor.Vertices)
    {
        vertex = {reader.ReadFloat(), reader.ReadFloat(), reader.ReadFloat(), reader.ReadFloat()};
        if (vertex.X >= -1 && vertex.X <= 1 && vertex.Y >= -1 && vertex.Y <= 1 && vertex.U >= 0 && vertex.U <= 1 &&
            vertex.V >= 0 && vertex.V <= 1)
        {
            continue;
        }
        return {Status::CorruptData};
    }
    for (uint32& texel : scene.Actor.Texels)
    {
        texel = reader.ReadWord();
    }
    outScene = scene;
    return {};
}

Result PlayStorage::LoadScore(uint32& outScore) const noexcept
{
    foundation::core::StaticArray<uint8, SAVE_BYTES> bytes{};
    const Result result = ReadExact(mMounts, filesystem::Root::User, PLAY_SAVE_NAME, {bytes.GetData(), SAVE_BYTES});
    if (result.Succeeded() == false)
    {
        return result;
    }
    Word schema = 0;
    LUDUS_REQUIRE(foundation::TryReadLittleEndian({bytes.GetData(), bytes.GetSize()}, schema) == true);
    if (schema != SAVE_SCHEMA)
    {
        return {Status::Unsupported};
    }
    LUDUS_REQUIRE(foundation::TryReadLittleEndian({bytes.GetData() + sizeof(schema), sizeof(outScore)}, outScore) ==
                  true);
    return {};
}

filesystem::PublicationResult PlayStorage::SaveScore(uint32 score) const noexcept
{
    foundation::core::StaticArray<uint8, SAVE_BYTES> bytes{};
    LUDUS_REQUIRE(foundation::TryWriteLittleEndian(SAVE_SCHEMA, {bytes.GetData(), bytes.GetSize()}) == true);
    LUDUS_REQUIRE(foundation::TryWriteLittleEndian(score, {bytes.GetData() + sizeof(SAVE_SCHEMA), sizeof(score)}) ==
                  true);
    filesystem::WriteOptions options;
    options.MaxBytes = SAVE_BYTES;
    return mSaves.Publish(PLAY_SAVE_NAME, {bytes.GetData(), bytes.GetSize()}, options);
}
} // namespace ludus::mobile

#if LUDUS_MOBILE_PLAY_SAVE_CHECKPOINT
namespace ludus::foundation::filesystem
{
// The external harness can stop or resume this test process after all temporary
// bytes have been synced and closed, while the destination still holds value A.
void ReachMobileSaveCheckpoint(const char* leaf) noexcept
{
    if (std::string_view{leaf} == mobile::PLAY_SAVE_NAME)
    {
        mobile::WritePlayRecord({"pre-publication", 0, 0, 0, 0, time::Now().Nanoseconds});
        (void)::raise(SIGSTOP);
    }
}
} // namespace ludus::foundation::filesystem
#endif
