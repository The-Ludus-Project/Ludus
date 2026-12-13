#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>

#include <ludus/audio/audio_system.h>
#include <ludus/content/limits.h>
#include <ludus/foundation/strings/static_string.hpp>

#include <string_view>

namespace ludus::first_person
{
struct PlayerAmbienceBinding;

/// One control owner per World. No device or file work until its first visible presentation.
class PlayerAmbience final
{
public:
    enum class State : foundation::uint8
    {
        Waiting,
        Silent,
        Preparing,
        Playing,
        Failed,
    };

    PlayerAmbience() noexcept;
    ~PlayerAmbience() noexcept;
    PlayerAmbience(const PlayerAmbience&) = delete;
    PlayerAmbience& operator=(const PlayerAmbience&) = delete;
    PlayerAmbience(PlayerAmbience&&) = delete;
    PlayerAmbience& operator=(PlayerAmbience&&) = delete;

    void SetSnapshotPath(std::string_view path) noexcept;
    /// Called after successful presentation. A hosted launch waits for the Editor's session-local receipt.
    void Service(const PlayerAmbienceBinding& binding, bool isVisible, audio::Mode mode = audio::Mode::Device) noexcept;
    [[nodiscard]] State GetState() const noexcept;
    [[nodiscard]] audio::AudioSystem* GetSystemOrNull() noexcept;

private:
    struct Session;
    foundation::core::UniquePtr<Session> mSession;
    foundation::StaticString<content::MAX_ROOT_BYTES> mDirectory;
    State mState = State::Waiting;
};
} // namespace ludus::first_person
