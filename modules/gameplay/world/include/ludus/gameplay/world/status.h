#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::gameplay::world
{
/// Result of a World operation or fixed tick. Tick callbacks use this status for their own failure.
enum class Status : foundation::uint8
{
    /// The operation completed successfully.
    Success,
    /// The entity handle is invalid in the current World.
    InvalidEntity,
    /// The entity already holds a component of the requested type.
    DuplicateComponent,
    /// The requested component is absent from the entity.
    MissingComponent,
    /// The current World phase or driver mode does not admit the operation.
    InvalidPhase,
    /// A supplied argument or configuration violates the operation's bounds.
    InvalidConfiguration,
    /// A bounded queue, pool or operation reached its capacity.
    CapacityExceeded,
    /// Required storage could not be allocated.
    AllocationFailure,
    /// The next required identity or sequence value cannot be issued without wrapping.
    IdentityExhausted
};
} // namespace ludus::gameplay::world
