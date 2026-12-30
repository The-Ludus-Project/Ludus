#include "trial.hpp"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/platform/base/window.h>
#include <ludus/platform/browser/window.h>

#include <emscripten.h>

namespace
{
using namespace trials;
namespace platform = ludus::platform;
namespace browser = platform::browser;
Trial gTrial;
platform::WindowManager gManager;
ludus::foundation::UniquePtr<platform::Window> gWindow;
uint64 gDropped = 0;

// clang-format off
EM_JS(void, AppendSample, (const float64* fields, usize count), {
    const first = fields / Float64Array.BYTES_PER_ELEMENT;
    Module.record(HEAPF64.subarray(first, first + count));
});
EM_JS(void, DrawRow, (const char* label, usize number, float32 y, float32 height, int highlight), {
    Module.drawRow(UTF8ToString(label), number, y, height, highlight);
});
EM_JS(void, EnableTrials, (const char* header), { Module.enable(UTF8ToString(header)); });
// clang-format on

bool ReadState(browser::WindowState& outState) noexcept
{
    return gWindow->HandleEvent({}) == true && gWindow->GetBrowserState(outState) == true && outState.Visible == true &&
           outState.CssHeight == static_cast<float64>(VIEWPORT_HEIGHT) &&
           outState.CssWidth == static_cast<float64>(VIEWPORT_WIDTH);
}
} // namespace

extern "C" EMSCRIPTEN_KEEPALIVE int StartTrial(int condition, usize task) noexcept
{
    browser::WindowState state;
    if (ReadState(state) == false || gTrial.Start(static_cast<Condition>(condition), task) == false)
    {
        return 0;
    }
    gDropped = state.DroppedEvents;
    browser::InputEvent event;
    while (gWindow->PollBrowserInput(event) == true)
    {
        // Discard input from before Start.
    }
    return 1;
}

// The DOM listener runs after Platform's listener on the same focused canvas.
// Consume exactly its event now, even when several inputs share a redraw.
extern "C" EMSCRIPTEN_KEEPALIVE int RecordWheel(float64 timestamp, float64 raw, int mode) noexcept
{
    browser::InputEvent event;
    while (gWindow->PollBrowserInput(event) == true)
    {
        if (event.Kind == browser::EventKind::Wheel)
        {
            const Sample sample = gTrial.Scroll({timestamp, raw, mode, event.WheelY});
            AppendSample(sample.GetData(), sample.GetSize());
            return 1;
        }
    }
    return 0;
}

extern "C" EMSCRIPTEN_KEEPALIVE int DrawFrame() noexcept
{
    browser::WindowState state;
    Sample sample;
    if (ReadState(state) == false || state.DroppedEvents != gDropped || gTrial.PrepareFrame(sample) == false)
    {
        return 0;
    }
    browser::InputEvent event;
    while (gWindow->PollBrowserInput(event) == true)
    {
        if (event.Kind == browser::EventKind::Wheel)
        {
            return 0;
        }
    }
    gTrial.DrawRows(DrawRow);
    AppendSample(sample.GetData(), sample.GetSize());
    return 1;
}

int main()
{
    if (gManager.Initialize({}) == false || gManager.CreateWindow({}, gWindow) == false)
    {
        return 1;
    }
    EnableTrials(HEADER);
    return 0;
}
