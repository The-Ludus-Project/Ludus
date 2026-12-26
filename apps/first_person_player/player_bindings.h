#pragma once

#include <ludus/input/key.h>

namespace ludus::first_person::bindings
{
// The built-in player uses physical keys. The Editor describes these same bindings at handoff.
inline constexpr input::Key FORWARD = input::Key::KeyW;
inline constexpr input::Key LEFT = input::Key::KeyA;
inline constexpr input::Key BACKWARD = input::Key::KeyS;
inline constexpr input::Key RIGHT = input::Key::KeyD;
inline constexpr input::Key JUMP = input::Key::Space;
inline constexpr input::Key CAPTURE = input::Key::Enter;
inline constexpr input::Key RELEASE = input::Key::Escape;
} // namespace ludus::first_person::bindings
