// Editor tests built with LUDUS_EDITOR_WORLD_DEMO=ON register the World Demo sample's editor
// services before the first test case, as the Editor's main does, so World-demo Worlds open.
#include "internal/world_demo_editor.h"

#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

namespace
{
class WorldDemoSupportListener final : public Catch::EventListenerBase
{
public:
    using Catch::EventListenerBase::EventListenerBase;

    void testRunStarting(const Catch::TestRunInfo& testRunInfo) override
    {
        static_cast<void>(testRunInfo);
        ludus::editor::RegisterWorldDemoSupport();
    }
};
} // namespace

CATCH_REGISTER_LISTENER(WorldDemoSupportListener)
