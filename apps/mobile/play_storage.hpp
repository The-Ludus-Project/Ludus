#pragma once

#include "play_draw.hpp"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/namespace.hpp>
#include <ludus/foundation/filesystem/persistence.hpp>

#include <string_view>

namespace ludus::mobile
{
namespace filesystem = foundation::filesystem;
namespace presentation = graphics::rhi::mobile;

inline constexpr foundation::usize MAX_PLAY_PACK_BYTES = foundation::usize{16} * 1024;
inline constexpr const char* PLAY_PACK_NAME = "mobile-play.lupak";
inline constexpr const char* PLAY_SAVE_NAME = "mobile-play.save";

inline constexpr foundation::usize MAX_RESOURCE_BYTES = 8192;
struct PlayResource final
{
    foundation::StaticArray<foundation::uint8, MAX_RESOURCE_BYTES> Bytes{};
    foundation::usize Size = 0;
};

struct PlayScene final
{
    presentation::PlayDrawConstants Actor{};
    foundation::float32 CameraHeight = 0;
    foundation::float32 StepDistance = 0;
    foundation::float32 CollectThreshold = 0;
};

struct PlayRoots final
{
    std::string_view SaveDirectory;
    std::string_view CacheDirectory;
};

class PlayStorage final
{
public:
    [[nodiscard]] filesystem::Result Mount(const filesystem::ProviderHandle& package, PlayRoots roots) noexcept;
    [[nodiscard]] filesystem::Result LoadScene(PlayScene& outScene) const noexcept;
    [[nodiscard]] filesystem::Result LoadResource(const char* name, PlayResource& outResource) const noexcept;
    [[nodiscard]] filesystem::Result LoadScore(foundation::uint32& outScore) const noexcept;
    [[nodiscard]] filesystem::PublicationResult SaveScore(foundation::uint32 score) const noexcept;

private:
    filesystem::MountSnapshot mMounts{};
    filesystem::WriteDirectory mSaves;
};
} // namespace ludus::mobile
