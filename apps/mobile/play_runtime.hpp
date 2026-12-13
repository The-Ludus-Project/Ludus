#pragma once

#include "play_storage.hpp"

#include <ludus/audio/audio_system.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/localization/catalog.hpp>

namespace ludus::mobile
{
enum class MemoryPressure : foundation::uint8
{
    None,
    Warning,
    Critical
};

enum class Caption : foundation::uint8
{
    Move,
    Collect,
    Save,
    Saved,
    Retry,
    Preserved,
    Count
};

class PlayCaptions final
{
public:
    [[nodiscard]] bool Load(const PlayStorage& storage) noexcept;
    [[nodiscard]] std::string_view GetText(Caption caption) const noexcept;

private:
    localization::Catalog mCatalog;
    foundation::StaticArray<localization::MessageBinding, static_cast<foundation::usize>(Caption::Count)> mBindings{};
};

// Owner-thread only. An interruption or route change destroys the entire
// device generation, including queued voices. No sound survives a restart.
class PlayAudio final
{
public:
    explicit PlayAudio(audio::Mode mode) noexcept;
    [[nodiscard]] audio::Status Start(const PlayStorage& storage) noexcept;
    void Stop() noexcept;
    [[nodiscard]] audio::Status Service() noexcept;
    [[nodiscard]] audio::Status PlayCollect() noexcept;
    [[nodiscard]] bool IsReady() const noexcept;

private:
    audio::Mode mMode;
    foundation::core::UniquePtr<audio::AudioSystem> mSystem;
    audio::ClipHandle mCollect{};
};
} // namespace ludus::mobile
