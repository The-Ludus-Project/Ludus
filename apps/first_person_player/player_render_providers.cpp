#include "player_render_providers.h"

#if defined(LUDUS_PLAYER_RENDER_CALLBACKS)
#    include <ludus_render/callbacks.hpp>
#endif

namespace ludus::first_person
{
RenderLogicProviders GetBuiltRenderLogicProviders() noexcept
{
    RenderLogicProviders providers;
    providers.ScriptProfile = GetBuiltScriptProfile();
#if defined(LUDUS_PLAYER_RENDER_CALLBACKS)
    providers.RegistryOrNull = &ludus_render::GetRegistry();
#endif
    return providers;
}
} // namespace ludus::first_person
