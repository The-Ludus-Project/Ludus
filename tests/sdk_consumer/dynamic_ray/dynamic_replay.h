#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::resources
{
struct SceneDefinition;
}
namespace ludus::testing
{
/// Run between RHI sessions. Optional input is the Editor's four-cube cooked World.
[[nodiscard]] foundation::int32 RunDynamicReplay(const resources::SceneDefinition* worldOrNull);
} // namespace ludus::testing
