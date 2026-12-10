#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/world/tick_driver.h>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/physics/fluid/field.h>

namespace ludus::first_person
{
struct PlayableSnapshot;

/// Simulation and surface geometry owned by one mounted Play World.
class PlayerFluidSurfaces final
{
public:
    /// Bind authored surfaces and replace their draw geometry. The source snapshot stays immutable.
    [[nodiscard]] bool Open(const PlayableSnapshot& snapshot,
                            foundation::Array<graphics::renderer::RenderGraphMesh>& inoutMeshes,
                            foundation::Array<graphics::renderer::RenderGraphItem>& inoutItems) noexcept;
    /// Advance bounded fixed ticks for this presentation clock sample. Returns false on simulation failure.
    [[nodiscard]] bool Advance(foundation::time::Timestamp now, bool isVisible) noexcept;
    /// Shift the fluid tick driver with the session's pause and resume.
    void SetPaused(bool isPaused) noexcept;
    /// Run one fluid tick while paused.
    [[nodiscard]] bool Step() noexcept;
    /// Geometry generation consumed by the render graph. Changes after a visible fluid advance.
    [[nodiscard]] foundation::uint64 GetRevision() const noexcept;

private:
    struct Surface final
    {
        physics::fluid::Field Field;
        foundation::Array<foundation::math::Vector3> PositionsMesh;
        foundation::Array<foundation::math::Vector3> NormalsMesh;
        foundation::Array<foundation::math::Vector2> TextureCoordinates;
        foundation::Array<foundation::uint32> Indices;
        foundation::float32 RestHeightMesh = 0;
        [[nodiscard]] bool Advance() noexcept;
        void UpdateGeometry() noexcept;
    };
    [[nodiscard]] static gameplay::world::Status tick(void* contextOrNull, gameplay::world::TickInput input) noexcept;
    foundation::Array<Surface> mSurfaces;
    gameplay::world::TickDriver mTickDriver;
    foundation::uint64 mRevision = 1;
};
} // namespace ludus::first_person
