#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::audio::midi::internal
{
/// Run `ludus-midi import` with the arguments after the verb.
/// @return A process exit status documented in docs/architecture/midi.md, "Import a cue into Content".
[[nodiscard]] int RunImport(int count, char** arguments) noexcept;
} // namespace ludus::audio::midi::internal
