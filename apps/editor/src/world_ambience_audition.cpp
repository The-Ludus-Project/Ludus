#include "internal/world_ambience_audition.h"

#include "ambience_zone_playback.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>

#include <QByteArray>

#include <new>

namespace ludus::editor
{
using namespace foundation;
namespace
{
/// master, sfx and music, as in the player.
constexpr usize BUS_COUNT = 3;
} // namespace

WorldAmbienceAudition::WorldAmbienceAudition() noexcept = default;

WorldAmbienceAudition::~WorldAmbienceAudition() noexcept
{
    Stop();
}

bool WorldAmbienceAudition::Start(const content::ambience::AmbienceZones& zones,
                                  const QString& contentDirectory,
                                  audio::Mode mode,
                                  QString& outError)
{
    Stop();
    StaticArray<audio::BusConfig, BUS_COUNT> buses{};
    buses[0].ParentIndex = audio::kNoParent;
    buses[1].ParentIndex = 0;
    buses[2].ParentIndex = 0;
    audio::SystemConfig config;
    config.SystemMode = mode;
    config.Buses = {buses.GetData(), buses.GetSize()};
    mSystem.Reset(new (std::nothrow) audio::AudioSystem());
    const audio::Status status = mSystem.Get() == nullptr ? audio::Status::OutOfMemory : mSystem->Initialize(config);
    if (status != audio::Status::Ok)
    {
        mSystem.Reset();
        outError = QStringLiteral("The audio device cannot be opened (%1). Choose an available stereo output in the "
                                  "system's sound settings and press Listen again.")
                       .arg(QString::fromUtf8(audio::ToString(status)));
        return false;
    }
    const QByteArray root = contentDirectory.toUtf8();
    mPlayback.Reset(new (std::nothrow) first_person::AmbienceZonePlayback(*mSystem));
    if (mPlayback.Get() == nullptr || mPlayback->TryConfigure(zones,
                                                              {root.constData(), static_cast<usize>(root.size())},
                                                              gameplay::ambience::MAX_AMBIENCE_ZONE_VOICES) == false)
    {
        Stop();
        outError =
            QStringLiteral("The zones cannot be played. Repair the problems listed for them, or move the project "
                           "to a shorter path.");
        return false;
    }
    return true;
}

void WorldAmbienceAudition::Stop() noexcept
{
    mPlayback.Reset();
    if (mSystem.Get() != nullptr)
    {
        static_cast<void>(mSystem->BeginShutdown());
        mSystem.Reset();
    }
}

void WorldAmbienceAudition::Service(const gameplay::ambience::AmbienceListener& listener, uint32 ticks) noexcept
{
    if (mPlayback.Get() != nullptr)
    {
        mPlayback->Service({ .Listener = listener, .Ticks = ticks });
        mPlayback->ClearEvents();
    }
}

bool WorldAmbienceAudition::IsPlaying() const noexcept
{
    return mPlayback.Get() != nullptr;
}

QString WorldAmbienceAudition::GetFailedCue() const
{
    if (mPlayback.Get() != nullptr)
    {
        for (const gameplay::ambience::AmbienceCueMix& cue : mPlayback->GetMixer().GetCues())
        {
            if (cue.State == gameplay::ambience::AmbienceCueState::Unavailable)
            {
                return QString::fromUtf8(cue.Cue.View());
            }
        }
    }
    return {};
}
} // namespace ludus::editor
