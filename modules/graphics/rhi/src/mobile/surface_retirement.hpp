#pragma once

#include "fixture.hpp"

#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::graphics::rhi::mobile
{
// A slot remains occupied until its backend has released the GPU resources and
// native lease. Only the current slot can render. A callback for an old generation
// cannot complete a recycled slot.
class SurfaceRetirement final
{
public:
    static constexpr usize CAPACITY = 3;
    static constexpr usize NO_SLOT = CAPACITY;

    [[nodiscard]] usize Attach(uint64 generation) noexcept;
    [[nodiscard]] usize Detach(uint64 generation) noexcept;
    [[nodiscard]] usize GetActive() const noexcept;
    [[nodiscard]] uint64 GetRetiringGeneration(usize slot) const noexcept;
    [[nodiscard]] bool Complete(usize slot, uint64 generation) noexcept;

private:
    foundation::core::StaticArray<uint64, CAPACITY> mGenerations{};
    usize mActive = NO_SLOT;
};
} // namespace ludus::graphics::rhi::mobile
