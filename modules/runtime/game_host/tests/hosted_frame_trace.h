#pragma once

#include "internal/frame_presenter.h"
#include "internal/host_session.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/platform/base/window.h>
#include <ludus/runtime/game_api/api.h>

// Shared by the session tests that drive HostSession::RunLoop from a replay window on one thread. The window's
// poll opens every loop iteration, so it can observe the previous iterations and queue control commands.
namespace ludus::runtime::game_host::tests
{
using UpdateCallback = decltype(game_api::GameApiTable::Update);
using QuiesceCallback = decltype(game_api::GameApiTable::Quiesce);
using ScriptDebugCallback = decltype(game_api::GameApiTable::ProcessScriptDebug);

struct HostedFrameTraceAccess
{
    static void AttachWindow(FramePresenter& inoutPresenter,
                             foundation::core::UniquePtr<platform::Window> window) noexcept
    {
        inoutPresenter.mWindow = foundation::core::Move(window);
        inoutPresenter.attachKeyboardSink();
    }

    static foundation::uint32 GetAbiMinor(const HostSession& session) noexcept
    {
        return session.mActive.Table().AbiMinor;
    }

    static UpdateCallback ReplaceUpdate(HostSession& inoutSession, UpdateCallback callback) noexcept
    {
        game_api::GameApiTable& table = inoutSession.mActive.Table_;
        const UpdateCallback original = table.Update;
        table.Update = callback;
        return original;
    }

    static QuiesceCallback ReplaceQuiesce(HostSession& inoutSession, QuiesceCallback callback) noexcept
    {
        game_api::GameApiTable& table = inoutSession.mActive.Table_;
        const QuiesceCallback original = table.Quiesce;
        table.Quiesce = callback;
        return original;
    }

    /// Give the loaded module a script debugger, as a provider advertising Capability::ScriptDebug has.
    static void InstallScriptDebug(HostSession& inoutSession, ScriptDebugCallback callback) noexcept
    {
        inoutSession.mActive.Table_.ProcessScriptDebug = callback;
        inoutSession.mActive.Metadata_.Capabilities |=
            static_cast<foundation::uint32>(game_api::Capability::ScriptDebug);
    }

    static foundation::uint64 GetSessionId(const HostSession& session) noexcept
    {
        return session.mSessionId;
    }

    static TimingReport GetTiming(const HostSession& session) noexcept
    {
        return session.mTiming.GetReport();
    }
};
} // namespace ludus::runtime::game_host::tests
