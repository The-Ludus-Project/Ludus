#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/runtime/world_data/session.hpp>

#include <string_view>

namespace ludus::runtime::world_data::internal
{
/// Fill in a failure and return its status.
WorldDataStatus
Fail(WorldDataError& outError, WorldDataStatus status, std::string_view message, std::string_view entity = {}) noexcept;

/// Counts that explain an exceeded bound, as in "12 extracted elements exceed the bound of 8. Raise it".
struct ExceededBound final
{
    usize Required = 0;
    std::string_view What = "";
    usize Allowed = 0;
    std::string_view Repair = "";
};

/// Fill in a failure whose message names its counts and return its status.
WorldDataStatus FailBound(WorldDataError& outError,
                          WorldDataStatus status,
                          const ExceededBound& bound,
                          std::string_view entity = {}) noexcept;

/// Report exhausted memory.
WorldDataStatus FailMemory(WorldDataError& outError) noexcept;
} // namespace ludus::runtime::world_data::internal
