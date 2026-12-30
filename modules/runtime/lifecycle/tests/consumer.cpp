// Standalone include and link check, deliberately without host or test framework headers.
#include <ludus/runtime/lifecycle/runner.h>

int main()
{
    namespace lifecycle = ludus::runtime::lifecycle;
    lifecycle::Runner runner({}, {}, {});
    if (runner.Begin() != lifecycle::BeginStatus::Started || runner.Advance() != lifecycle::State::Ready)
    {
        return 1;
    }
    runner.RequestStop();
    return runner.Advance() == lifecycle::State::Stopped ? 0 : 1;
}
