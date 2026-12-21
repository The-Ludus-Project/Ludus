#pragma once

#include "internal/runtime.h"
#include <ludus/foundation/containers/array.hpp>
#include <ludus/runtime/render_scripts/host.hpp>

namespace ludus::runtime::render_scripts
{
struct Interpreter
{
    Array<uint8> Code;
    scripting::Runtime Runtime;
    uint32 StepLimit = 0;
    Status Load(BorrowedView<const uint8> code, Limits limits) noexcept;
    Status Invoke(const Event& event, Commands& inoutCommands) noexcept;
};
} // namespace ludus::runtime::render_scripts
