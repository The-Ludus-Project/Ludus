#include "internal/frame_presenter.h"
#include "internal/host_session.h"

#include <ludus/runtime/game_host/host.h>

namespace ludus::runtime::game_host
{
RunResult RunStatic(const HostConfig& config, StaticEntryFn entryOrNull) noexcept
{
    if (entryOrNull == nullptr)
    {
        return RunResult::BadArguments;
    }
    if (config.ControlFd >= 0 || config.AwaitLoad == true)
    {
        return RunResult::ProtocolError;
    }

    FramePresenter presenter;
    HostSession session(config.ProjectId, config.GameId, -1, config.ProjectEpoch);
    if (session.LoadStatic(entryOrNull, config.InitialGeneration, config.AuthoredDocument) == false)
    {
        return session.InitialFailure();
    }
    const RunResult started = presenter.Start(config.Mode);
    if (started != RunResult::Ok)
    {
        return started;
    }
    return session.RunLoop(config.MaxFrames, &presenter);
}
} // namespace ludus::runtime::game_host
