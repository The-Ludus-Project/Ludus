#include "internal/game_controller_mapping.h"

#include <ludus/foundation/time/timers.hpp>

#include <windows.h>

#include <xinput.h>

namespace ludus::editor
{
using namespace foundation;
using namespace foundation::time;

namespace
{
static_assert(XINPUT_BIT_UP == XINPUT_GAMEPAD_DPAD_UP && XINPUT_BIT_DOWN == XINPUT_GAMEPAD_DPAD_DOWN &&
              XINPUT_BIT_LEFT == XINPUT_GAMEPAD_DPAD_LEFT && XINPUT_BIT_RIGHT == XINPUT_GAMEPAD_DPAD_RIGHT);
static_assert(XINPUT_BIT_MENU == XINPUT_GAMEPAD_START && XINPUT_BIT_VIEW == XINPUT_GAMEPAD_BACK);
static_assert(XINPUT_BIT_LEFT_SHOULDER == XINPUT_GAMEPAD_LEFT_SHOULDER &&
              XINPUT_BIT_RIGHT_SHOULDER == XINPUT_GAMEPAD_RIGHT_SHOULDER);
static_assert(XINPUT_BIT_A == XINPUT_GAMEPAD_A && XINPUT_BIT_B == XINPUT_GAMEPAD_B &&
              XINPUT_BIT_X == XINPUT_GAMEPAD_X && XINPUT_BIT_Y == XINPUT_GAMEPAD_Y);
static_assert(XUSER_MAX_COUNT <= MAX_CONTROLLERS);

using GetStateFunction = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

/// Load XInput from the system directory. The Editor also starts on a Windows installation that lacks it.
[[nodiscard]] GetStateFunction LoadGetStateOrNull() noexcept
{
    const HMODULE moduleOrNull = LoadLibraryExW(L"xinput1_4.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (moduleOrNull == nullptr)
    {
        return nullptr;
    }
    // Restore the documented WINAPI signature erased by GetProcAddress.
    return reinterpret_cast<GetStateFunction>(GetProcAddress(moduleOrNull, "XInputGetState"));
}

class XInputReader final
{
public:
    [[nodiscard]] ControllerState Read() noexcept
    {
        if (mGetStateOrNull == nullptr)
        {
            return {};
        }
        // Asking for a slot without a controller is slow. Thanks to Microsoft, "Getting Started With XInput"
        // (https://learn.microsoft.com/windows/win32/xinput/getting-started-with-xinput), for the advice to look for
        // new controllers only every few seconds.
        constexpr uint64 SCAN_INTERVAL_SECONDS = 2;
        const Timestamp now = Now();
        const bool isScanDue = mScan.IsArmed() == false || mScan.IsExpired(now) == true;
        if (isScanDue == true)
        {
            static_cast<void>(mScan.Arm(now, Seconds(SCAN_INTERVAL_SECONDS)));
        }
        for (DWORD i = 0; i < XUSER_MAX_COUNT; ++i)
        {
            if (mStates[i].IsConnected == true || isScanDue == true)
            {
                mStates[i] = readSlot(i);
            }
        }
        return mSelection.Choose(mStates);
    }

private:
    [[nodiscard]] ControllerState readSlot(DWORD slot) const noexcept
    {
        XINPUT_STATE state{};
        if (mGetStateOrNull(slot, &state) != ERROR_SUCCESS)
        {
            return {};
        }
        return MapXInputReading(
        {
            .Buttons = state.Gamepad.wButtons,
            .LeftTrigger = state.Gamepad.bLeftTrigger,
            .RightTrigger = state.Gamepad.bRightTrigger,
            .LeftStickX = state.Gamepad.sThumbLX,
            .LeftStickY = state.Gamepad.sThumbLY,
        });
    }

    GetStateFunction mGetStateOrNull = LoadGetStateOrNull();
    StaticArray<ControllerState, XUSER_MAX_COUNT> mStates{};
    ControllerSelection mSelection;
    Deadline mScan;
};
} // namespace

ControllerState ReadGameController()
{
    static XInputReader reader;
    return reader.Read();
}
} // namespace ludus::editor
