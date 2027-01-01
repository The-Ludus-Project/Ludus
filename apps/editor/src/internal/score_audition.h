#pragma once
#include "internal/audio_preview.h"
#include <ludus/audio/content/music_director.h>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::editor
{
/// One candidate or playing generation. Only the preview worker touches these leases.
/// The director stops its voices before the loader releases the score and resident accents.
class ScoreAudition final
{
public:
    ScoreAudition(audio::AudioSystem& inoutSystem, const ScoreRequest& request);
    [[nodiscard]] bool Begin();
    [[nodiscard]] content::Status Poll(const audio::content::Routing& routing);
    [[nodiscard]] audio::Status Start();
    [[nodiscard]] audio::Status Control(const ScoreControl& control);
    [[nodiscard]] QString Update();
    [[nodiscard]] foundation::uint64 Run() const noexcept;
    [[nodiscard]] QString Dependency() const;

private:
    audio::AudioSystem& mSystem;
    audio::content::Loader mLoader;
    audio::content::MusicDirector mDirector;
    audio::content::MusicScore mScore;
    audio::content::Lease mLease;
    foundation::StaticArray<audio::content::Lease, audio::content::MAX_MUSIC_STINGERS> mAccents{};
    foundation::usize mLoaded = 0;
    ScoreRequest mRequest;
    QByteArray mDependency;
    foundation::uint64 mOrigin = 0;
    foundation::uint64 mTarget = 0;
    foundation::uint32 mCueCapacityRetries = 0;
    QString mCue;
    QString mError;
    bool mHasOrigin = false;
    bool mHasScore = false;
    bool mIsDeferred = false;
    bool mHasRequested = false;
    bool mHasObserved = false;
    [[nodiscard]] audio::Status select(const QByteArray& state, foundation::uint64 frame);
};
} // namespace ludus::editor
