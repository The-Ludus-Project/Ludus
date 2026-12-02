#include "surface_retirement.hpp"

namespace ludus::graphics::rhi::mobile
{
usize SurfaceRetirement::Attach(uint64 generation) noexcept
{
    if (generation == 0 || mActive != NO_SLOT)
    {
        return NO_SLOT;
    }
    usize available = NO_SLOT;
    for (usize slot = 0; slot < CAPACITY; ++slot)
    {
        if (mGenerations[slot] == generation)
        {
            return NO_SLOT;
        }
        if (available == NO_SLOT && mGenerations[slot] == 0)
        {
            available = slot;
        }
    }
    if (available != NO_SLOT)
    {
        mGenerations[available] = generation;
        mActive = available;
    }
    return available;
}

usize SurfaceRetirement::Detach(uint64 generation) noexcept
{
    if (mActive == NO_SLOT || mGenerations[mActive] != generation)
    {
        return NO_SLOT;
    }
    const usize detached = mActive;
    mActive = NO_SLOT;
    return detached;
}

usize SurfaceRetirement::GetActive() const noexcept
{
    return mActive;
}

uint64 SurfaceRetirement::GetRetiringGeneration(usize slot) const noexcept
{
    return slot < CAPACITY && slot != mActive ? mGenerations[slot] : 0;
}

bool SurfaceRetirement::Complete(usize slot, uint64 generation) noexcept
{
    if (generation == 0 || GetRetiringGeneration(slot) != generation)
    {
        return false;
    }
    mGenerations[slot] = 0;
    return true;
}
} // namespace ludus::graphics::rhi::mobile
