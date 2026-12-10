#pragma once

#include "play_draw.hpp"

#include <ludus/foundation/filesystem/namespace.hpp>
#include <ludus/foundation/filesystem/persistence.hpp>

namespace ludus::mobile
{
namespace filesystem = foundation::filesystem;
namespace presentation = graphics::rhi::mobile;

inline constexpr foundation::usize MAX_PLAY_PACK_BYTES = 16 * 1024;
inline constexpr const char* PLAY_PACK_NAME = "mobile-play.lupak";
inline constexpr const char* PLAY_SAVE_NAME = "mobile-play.save";

struct PlayScene final
{
    presentation::PlayDrawConstants Actor{};
    foundation::float32 CameraHeight = 0;
};

class PlayStorage final
{
public:
    [[nodiscard]] filesystem::Result
    Mount(const filesystem::ProviderHandle& package, std::string_view saves, std::string_view cache = {}) noexcept;
    [[nodiscard]] filesystem::Result LoadScene(PlayScene& outScene) const noexcept;
    [[nodiscard]] filesystem::Result LoadScore(foundation::uint32& outScore) const noexcept;
    [[nodiscard]] filesystem::PublicationResult SaveScore(foundation::uint32 score) const noexcept;

private:
    filesystem::MountSnapshot mMounts{};
    filesystem::WriteDirectory mSaves{};
};
} // namespace ludus::mobile
