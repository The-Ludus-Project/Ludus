#include "internal/score_audition.h"
#include <ludus/foundation/base/checked_integer.hpp>

namespace ludus::editor
{
using namespace foundation;
namespace
{
/// Allow the decode worker to acknowledge stopped streams across several preview updates.
constexpr uint32 MAX_CUE_CAPACITY_RETRIES = 6;
QString Describe(std::string_view value)
{
    return QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size()));
}
} // namespace
ScoreAudition::ScoreAudition(audio::AudioSystem& inoutSystem, const ScoreRequest& request)
    : mSystem(inoutSystem), mLoader(inoutSystem), mDirector(inoutSystem, mLoader), mRequest(request),
      mDependency(request.Id)
{
}
uint64 ScoreAudition::Run() const noexcept
{
    return mRequest.Run;
}
QString ScoreAudition::Dependency() const
{
    return QString::fromUtf8(mDependency);
}
bool ScoreAudition::Begin()
{
    return mLoader.BeginScoreDraft(mRequest.Root.constData(),
                                   mRequest.Id.constData(),
                                   {mRequest.Json.constData(), static_cast<usize>(mRequest.Json.size())}) ==
           content::Status::Pending;
}
content::Status ScoreAudition::Poll(const audio::content::Routing& routing)
{
    content::Diagnostic diagnostic;
    audio::content::Lease lease;
    const content::Status status = mLoader.Poll(routing, lease, diagnostic);
    if (status != content::Status::Ok)
    {
        return status;
    }
    if (mHasScore == false)
    {
        uint32 bus = 0;
        if (mLoader.GetMusicScore(lease, mScore, bus) != content::Status::Ok)
        {
            return content::Status::Invalid;
        }
        mLease = lease;
        mHasScore = true;
    }
    else
    {
        audio::content::Sound sound;
        audio::app::EventDescriptor event;
        if (mLoader.GetSound(lease, sound, event) != content::Status::Ok || event.Looping == true)
        {
            return content::Status::Invalid;
        }
        mAccents[mLoaded++] = lease;
    }
    if (mLoaded == mScore.StingerCount)
    {
        return content::Status::Ok;
    }
    const std::string_view sound = mScore.Stingers[mLoaded].Sound.View();
    mDependency = Describe(sound).toUtf8();
    return mLoader.Begin(mRequest.Root.constData(), sound);
}
audio::Status ScoreAudition::Start()
{
    return mDirector.Start(mLease, mRequest.Intensity);
}
audio::Status ScoreAudition::select(const QByteArray& state, uint64 frame)
{
    const audio::content::MusicTransport before = mDirector.GetTransport();
    const audio::Status result = mDirector.SelectState(state.constData(), { .RequestedFrame = frame });
    if (result == audio::Status::Ok || result == audio::Status::Pending)
    {
        const audio::content::MusicTransport plan = mDirector.GetTransport();
        mHasRequested = plan.HasPlan;
        mIsDeferred = false;
        for (usize i = 0; i < mScore.TransitionCount && plan.HasPlan == true; ++i)
        {
            const audio::content::MusicTransition& edge = mScore.Transitions[i];
            uint64 expected = 0;
            if (edge.From.View() == before.ActiveSection.View() && edge.To.View() == plan.PendingSection.View() &&
                audio::content::QuantizeMusicFrame(mScore,
                                                   mSystem.GetSampleRate(),
                                                   edge.Quantize,
                                                   mOrigin,
                                                   frame,
                                                   expected) == true)
            {
                mIsDeferred = plan.BoundaryFrame > expected;
                break;
            }
        }
        mHasObserved = false;
        mCue = plan.HasPlan == true ? Describe(before.ActiveSection.View()) + QStringLiteral(" → ") +
                                          Describe(plan.PendingSection.View())
                                    : QString();
    }
    return result;
}
audio::Status ScoreAudition::Control(const ScoreControl& control)
{
    audio::SystemSnapshot clock;
    mSystem.GetSystemSnapshot(clock);
    const audio::content::MusicCueTime cue{ .RequestedFrame = clock.RenderFrame };
    switch (control.Operation)
    {
        case ScoreControl::Action::State:
            if (mHasOrigin == false)
            {
                return audio::Status::NotReady;
            }
            mRequest.Destination.clear();
            return select(control.Id, clock.RenderFrame);
        case ScoreControl::Action::Intensity:
            return mDirector.SetIntensity(control.Intensity, cue);
        case ScoreControl::Action::Stinger:
            for (usize i = 0; i < mLoaded; ++i)
            {
                if (mScore.Stingers[i].Id.View() == control.Id.constData())
                {
                    return mDirector.PlayStinger(control.Id.constData(), mAccents[i], 0, cue);
                }
            }
            break;
    }
    return audio::Status::InvalidArgument;
}
QString ScoreAudition::Update()
{
    const audio::Status result = mDirector.Service();
    audio::content::MusicTransport transport = mDirector.GetTransport();
    if (result != audio::Status::Ok && result != audio::Status::Pending)
    {
        mError = QStringLiteral("Playback %1. Check stem lengths and routing, then restart.")
                     .arg(QString::fromUtf8(audio::ToString(result)));
    }
    if (mHasOrigin == false && transport.SectionFrame > 0)
    {
        mOrigin = transport.AppliedFrame;
        mHasOrigin = true;
        uint64 next = 0;
        if (TryAdd(mOrigin, uint64{1}, next) == false ||
            audio::content::QuantizeMusicFrame(mScore,
                                               mSystem.GetSampleRate(),
                                               audio::content::MusicBoundary::Beat,
                                               mOrigin,
                                               next,
                                               mTarget) == false)
        {
            mError = QStringLiteral("Cannot compute the first beat. Check the tempo and restart.");
            mRequest.Destination.clear();
        }
    }
    audio::SystemSnapshot clock;
    mSystem.GetSystemSnapshot(clock);
    if (mHasOrigin == true && mRequest.Destination.isEmpty() == false &&
        (mRequest.IsLate == false || clock.RenderFrame > mTarget))
    {
        const audio::Status selected = select(mRequest.Destination, mTarget);
        // A handoff stops the old voices after Start succeeds. Their slots can remain
        // pinned until the worker observes the stop. Preserve the original request frame.
        if (selected == audio::Status::StreamCapacity && mCueCapacityRetries < MAX_CUE_CAPACITY_RETRIES)
        {
            ++mCueCapacityRetries;
        }
        else
        {
            mRequest.Destination.clear();
            if (selected != audio::Status::Ok && selected != audio::Status::Pending)
            {
                mError = QStringLiteral("Cue %1. Check the edge and restart from its source.")
                             .arg(QString::fromUtf8(audio::ToString(selected)));
            }
        }
        transport = mDirector.GetTransport();
    }
    uint64 nextBeat = 0;
    const bool hasBeat = mHasOrigin == true && audio::content::QuantizeMusicFrame(mScore,
                                                                                  clock.SampleRate,
                                                                                  audio::content::MusicBoundary::Beat,
                                                                                  mOrigin,
                                                                                  clock.RenderFrame,
                                                                                  nextBeat);
    QString summary = QStringLiteral("%1 · %2 Hz · section frame %3 · held %4")
                          .arg(Describe(transport.ActiveSection.View()))
                          .arg(clock.SampleRate)
                          .arg(transport.SectionFrame)
                          .arg(transport.HeldFrames);
    if (hasBeat == true)
    {
        summary += QStringLiteral(" · beat grid +%1").arg(nextBeat - mOrigin);
    }
    if (mHasRequested == true)
    {
        if (transport.HasPlan == false && transport.AppliedFrame >= transport.BoundaryFrame)
        {
            mHasObserved = true;
        }
        summary += QStringLiteral("\n%1 · request +%2 · %3 +%4 · observed %5")
                       .arg(mCue)
                       .arg(transport.RequestedFrame - mOrigin)
                       .arg(transport.Incoming.IsValid() == true || mHasObserved == true ? QStringLiteral("accepted")
                                                                                         : QStringLiteral("planned"))
                       .arg(transport.BoundaryFrame - mOrigin)
                       .arg(mHasObserved == true ? QStringLiteral("+%1").arg(transport.AppliedFrame - mOrigin)
                                                 : QStringLiteral("—"));
        if (mIsDeferred == true)
        {
            summary += QStringLiteral(" · deferred");
        }
    }
    if (mError.isEmpty() == false)
    {
        summary += QLatin1Char('\n') + mError;
    }
    return summary;
}
} // namespace ludus::editor
