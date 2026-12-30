// Native journeys model a returning author. Offscreen tests also cover a fresh install.
#include "internal/code_keymap.h"

#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include <QGuiApplication>
#include <QString>

namespace
{
/// Use the default profile on native platforms unless a test has selected another.
class NativeSessionListener final : public Catch::EventListenerBase
{
public:
    using Catch::EventListenerBase::EventListenerBase;

    void testCaseStarting(const Catch::TestCaseInfo& testInfo) override
    {
        static_cast<void>(testInfo);
        if (QGuiApplication::platformName() == QStringLiteral("offscreen"))
        {
            return;
        }
        ludus::editor::CodeKeymap keymap;
        if (keymap.HasStoredProfile() == false)
        {
            keymap.SetActiveProfile(ludus::editor::CodeKeymapProfile::Ludus);
        }
    }
};
} // namespace

CATCH_REGISTER_LISTENER(NativeSessionListener)
