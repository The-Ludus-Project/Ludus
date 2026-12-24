// Thanks to Robert Bridson, Fluid Simulation for Computer Graphics, second
// edition (2015), chapter 3 and sections 12.2-12.3, pp. 180-183, and his UBC
// "Shallow water" lecture (2005), for semi-Lagrangian tracing, staggered
// velocities and height-driven pressure:
// https://www.cs.ubc.ca/~rbridson/courses/533d-fall-2005/nov17-cs533d-slides.pdf
// Ludus assumes a flat bed; its drainage limiter, substep factor, caps and foam
// heuristic are local choices, not source recipes. Reviewed sources and the
// departure from incompressible projection: docs/architecture/fluid-field-reference-review.md.
#include <ludus/physics/fluid/field.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <new>

namespace ludus::physics::fluid
{
namespace math = foundation::math;
using foundation::core::Array;
namespace
{
/// Largest initial height magnitude, as a multiple of the rest depth.
constexpr float64 MAX_INITIAL_HEIGHT_DEPTHS = 16.0;
/// Largest horizontal displacement magnitude, per axis: admitted initially and kept by transport.
constexpr float64 MAX_DISPLACEMENT = 12.0;
/// Smallest and largest stroke radius or spacing, in metres.
constexpr float64 MIN_STROKE_EXTENT = 1e-6;
constexpr float64 MAX_STROKE_EXTENT = 2000.0;
/// Largest stroke strength magnitude, as a velocity change per metre of stroke.
constexpr float64 MAX_STROKE_STRENGTH = 1000.0;
/// Largest foam coverage that settling may discard: below one step of an 8-bit display.
constexpr float64 MAX_SETTLED_FOAM = 1.0 / 512.0;
/// Largest configurable substep bound for one advance.
constexpr usize MAX_CONFIGURED_SUBSTEPS = 4096;
/// Longest single advance, in seconds.
constexpr float64 MAX_ADVANCE_SECONDS = 0.25;
using Cell = CellState;
struct GridSize final
{
    usize Width;
    usize Height;
};
// FoundationMath's Lerp formula, in this translation unit so the solver's innermost loop can inline it.
// This file and FoundationMath both disable floating-point contraction, so results stay bit-identical.
[[nodiscard]] LUDUS_INLINE float64 Blend(float64 first, float64 second, float64 weight) noexcept
{
    return (1.0 - weight) * first + weight * second;
}
// Face/scalar bilinear interpolation. Solid faces are already zeroed.
[[nodiscard]] float64 Interpolate(const float64* values, GridSize size, Point coordinate) noexcept
{
    const auto width = size.Width;
    const auto height = size.Height;
    auto x = coordinate.X;
    auto y = coordinate.Y;
    x = math::Clamp(x, 0.0, static_cast<float64>(width - 1));
    y = math::Clamp(y, 0.0, static_cast<float64>(height - 1));
    const auto ix = static_cast<usize>(x);
    const auto iy = static_cast<usize>(y);
    const auto nx = math::Min(ix + 1, width - 1);
    const auto ny = math::Min(iy + 1, height - 1);
    const float64 fx = x - static_cast<float64>(ix);
    const float64 fy = y - static_cast<float64>(iy);
    return Blend(Blend(values[iy * width + ix], values[iy * width + nx], fx),
                 Blend(values[ny * width + ix], values[ny * width + nx], fx),
                 fy);
}
} // namespace

struct Field::Storage final
{
    Config Settings;
    usize Width = 0;
    usize Height = 0;
    usize CellCount = 0;
    usize UFaceCount = 0;
    usize VFaceCount = 0;
    Array<float64> U, V, NextU, NextV, Pressure, DrainScale;
    Array<Cell> Cells, NextCells;
    Array<uint8> Solid;
    Array<BoundaryFace> Boundaries;
    usize BoundaryCount = 0;
    Point HalfExtent;
    float64 Dx = 1.0;
    float64 Dy = 1.0;
    bool Active = false;
    bool HasPressure = false;
    bool HasBoundaryFlow = false;
    /// Simulated seconds of calm since the last forcing or disturbance.
    float64 CalmSeconds = 0.0;

    [[nodiscard]] usize CellIndex(usize x, usize y) const noexcept
    {
        return y * Width + x;
    }
    [[nodiscard]] bool Fluid(usize x, usize y) const noexcept
    {
        return x < Width && y < Height && Solid[CellIndex(x, y)] == 0;
    }
    [[nodiscard]] bool OpenU(usize x, usize y) const noexcept
    {
        return x > 0 && x < Width && Fluid(x - 1, y) && Fluid(x, y);
    }
    [[nodiscard]] bool OpenV(usize x, usize y) const noexcept
    {
        return y > 0 && y < Height && Fluid(x, y - 1) && Fluid(x, y);
    }
    /// Whether a point lies strictly inside the basin; false for a nonfinite coordinate.
    [[nodiscard]] bool IsInside(Point p) const noexcept
    {
        return math::Abs(p.X) < HalfExtent.X && math::Abs(p.Y) < HalfExtent.Y;
    }
    [[nodiscard]] bool Wet(Point p) const noexcept
    {
        if (IsInside(p) == false)
        {
            return false;
        }
        return Fluid(static_cast<usize>((p.X + HalfExtent.X) / Dx), static_cast<usize>((p.Y + HalfExtent.Y) / Dy));
    }
    [[nodiscard]] bool ClearSegment(Point start, Point end) const noexcept
    {
        if (IsInside(start) == false || IsInside(end) == false)
        {
            return false;
        }
        const Point a{(start.X + HalfExtent.X) / Dx, (start.Y + HalfExtent.Y) / Dy};
        const Point b{(end.X + HalfExtent.X) / Dx, (end.Y + HalfExtent.Y) / Dy};
        auto x = static_cast<foundation::isize>(a.X);
        auto y = static_cast<foundation::isize>(a.Y);
        const auto endX = static_cast<foundation::isize>(b.X);
        const auto endY = static_cast<foundation::isize>(b.Y);
        if (Fluid(static_cast<usize>(x), static_cast<usize>(y)) == false ||
            Fluid(static_cast<usize>(endX), static_cast<usize>(endY)) == false)
        {
            return false;
        }
        // Most traces stay inside one cell; skip the traversal setup.
        if (x == endX && y == endY)
        {
            return true;
        }
        const Point delta{b.X - a.X, b.Y - a.Y};
        const foundation::isize sx = delta.X < 0.0 ? -1 : 1;
        const foundation::isize sy = delta.Y < 0.0 ? -1 : 1;
        const auto fluid = [&](foundation::isize cx, foundation::isize cy) noexcept {
            return cx >= 0 && cy >= 0 && Fluid(static_cast<usize>(cx), static_cast<usize>(cy));
        };
        // Exact cell traversal, including both neighbors at a corner crossing.
        // Endpoint sampling alone can miss arbitrarily short solid intersections.
        while (x != endX || y != endY)
        {
            const float64 tx = x == endX ? 2.0 : (static_cast<float64>(x + (sx > 0 ? 1 : 0)) - a.X) / delta.X;
            const float64 ty = y == endY ? 2.0 : (static_cast<float64>(y + (sy > 0 ? 1 : 0)) - a.Y) / delta.Y;
            if (math::Abs(tx - ty) <= 1e-12)
            {
                if (fluid(x + sx, y) == false || fluid(x, y + sy) == false)
                {
                    return false;
                }
                x += sx;
                y += sy;
            }
            else if (tx < ty)
            {
                x += sx;
            }
            else
            {
                y += sy;
            }
            if (fluid(x, y) == false)
            {
                return false;
            }
        }
        return true;
    }
    [[nodiscard]] float64 GetVelocityX(Point p) const noexcept
    {
        return Interpolate(U.GetData(),
                           {Width + 1, Height},
                           {(p.X + HalfExtent.X) / Dx, (p.Y + HalfExtent.Y) / Dy - 0.5});
    }
    [[nodiscard]] float64 GetVelocityY(Point p) const noexcept
    {
        return Interpolate(V.GetData(),
                           {Width, Height + 1},
                           {(p.X + HalfExtent.X) / Dx - 0.5, (p.Y + HalfExtent.Y) / Dy});
    }
    [[nodiscard]] Point Velocity(Point p) const noexcept
    {
        return {GetVelocityX(p), GetVelocityY(p)};
    }
    [[nodiscard]] Cell Material(Point p) const noexcept
    {
        const float64 x = math::Clamp((p.X + HalfExtent.X) / Dx - 0.5, 0.0, static_cast<float64>(Width - 1));
        const float64 y = math::Clamp((p.Y + HalfExtent.Y) / Dy - 0.5, 0.0, static_cast<float64>(Height - 1));
        const auto ix = static_cast<usize>(x);
        const auto iy = static_cast<usize>(y);
        const auto nx = math::Min(ix + 1, Width - 1);
        const auto ny = math::Min(iy + 1, Height - 1);
        const float64 fx = x - static_cast<float64>(ix), fy = y - static_cast<float64>(iy);
        // Renormalize fluid weights so rock values cannot leak into water.
        Cell result;
        float64 total = 0.0;
        for (usize j = 0; j < 2; ++j)
        {
            for (usize i = 0; i < 2; ++i)
            {
                const usize index = CellIndex(i == 0 ? ix : nx, j == 0 ? iy : ny);
                const float64 weight = (i == 0 ? 1.0 - fx : fx) * (j == 0 ? 1.0 - fy : fy);
                if (Solid[index] == 0)
                {
                    total += weight;
                    result.Height += Cells[index].Height * weight;
                    result.Foam += Cells[index].Foam * weight;
                    result.DisplacementX += Cells[index].DisplacementX * weight;
                    result.DisplacementY += Cells[index].DisplacementY * weight;
                }
            }
        }
        if (total > 0.0)
        {
            result.Height /= total;
            result.Foam /= total;
            result.DisplacementX /= total;
            result.DisplacementY /= total;
        }
        return result;
    }
    [[nodiscard]] Point Departure(Point p, float64 dt) const noexcept
    {
        const Point velocity = Velocity(p);
        const Point middle{p.X - velocity.X * dt * 0.5, p.Y - velocity.Y * dt * 0.5};
        const Point midVelocity = Velocity(middle);
        const Point back{p.X - midVelocity.X * dt, p.Y - midVelocity.Y * dt};
        // CFL limits traces to less than a cell; reject solid-crossing traces.
        return ClearSegment(p, middle) && ClearSegment(middle, back) ? back : p;
    }
    [[nodiscard]] float64 Divergence(usize x, usize y) const noexcept
    {
        return (U[y * (Width + 1) + x + 1] - U[y * (Width + 1) + x]) / Dx +
               (V[(y + 1) * Width + x] - V[y * Width + x]) / Dy;
    }
    [[nodiscard]] float64 Curl(Point p) const noexcept
    {
        return (Velocity({p.X + Dx * 0.5, p.Y}).Y - Velocity({p.X - Dx * 0.5, p.Y}).Y) / Dx -
               (Velocity({p.X, p.Y + Dy * 0.5}).X - Velocity({p.X, p.Y - Dy * 0.5}).X) / Dy;
    }
    struct BoundaryLocation final
    {
        usize CellIndex;
        usize FaceIndex;
        bool IsU;
        float64 Sign;
    };

    // Convert the outward convention to the staggered array's positive axis.
    [[nodiscard]] BoundaryLocation LocateBoundary(const BoundaryFace& face) const noexcept
    {
        const bool isU = face.Side == BoundarySide::West || face.Side == BoundarySide::East;
        const bool isPositive = face.Side == BoundarySide::East || face.Side == BoundarySide::North;
        const usize x = isU == true ? (isPositive == true ? Width : 0) : face.Index;
        const usize y = isU == true ? face.Index : (isPositive == true ? Height : 0);
        return {CellIndex(math::Min(x, Width - 1), math::Min(y, Height - 1)),
                y * (isU == true ? Width + 1 : Width) + x,
                isU,
                isPositive == true ? 1.0 : -1.0};
    }

    [[nodiscard]] float64 GetBoundarySpeed(const BoundaryFace& face, usize cell) const noexcept
    {
        if (face.NormalVelocity <= 0.0)
        {
            return face.NormalVelocity;
        }
        const float64 depth = Settings.Depth + Cells[cell].Height;
        return depth > Settings.MinimumDepth
                   ? math::Min(Settings.MaxSpeed, face.ExteriorDepth * face.NormalVelocity / depth)
                   : 0.0;
    }

    void SetBoundaryVelocity() noexcept
    {
        for (usize i = 0; i < BoundaryCount; ++i)
        {
            const BoundaryFace& face = Boundaries[i];
            const BoundaryLocation location = LocateBoundary(face);
            (location.IsU == true ? U : V)[location.FaceIndex] =
                location.Sign * GetBoundarySpeed(face, location.CellIndex);
        }
    }

    // Thanks to Alexey Stomakhin and Andrew Selle, "Fluxed Animated Boundary Method",
    // SIGGRAPH 2017, sections 4.1-4.4 (https://alexey.stomakhin.com/research/siggraph2017_fab.pdf).
    // Relative normal motion selects source or sink. Here the boundary is stationary
    // and we transport water columns on the grid, without particle reseeding.
    void WriteBoundaryFluxes(float64 dt, StepInfo& inoutInfo) noexcept
    {
        for (usize i = 0; i < BoundaryCount; ++i)
        {
            const BoundaryFace& face = Boundaries[i];
            const BoundaryLocation location = LocateBoundary(face);
            const float64 width = location.IsU == true ? Dy : Dx;
            const float64 requested = face.ExteriorDepth * face.NormalVelocity;
            float64 flux = requested;
            if (requested > 0.0)
            {
                inoutInfo.RequestedOutflow += requested * width * dt;
                const float64 depth = Settings.Depth + Cells[location.CellIndex].Height;
                flux = math::Min(requested, Settings.MaxSpeed * math::Max(0.0, depth));
            }
            else
            {
                inoutInfo.RequestedInflow -= requested * width * dt;
                inoutInfo.RealizedInflow -= flux * width * dt;
            }
            (location.IsU == true ? NextU : NextV)[location.FaceIndex] = location.Sign * flux;
        }
    }

    void ApplyBoundaryLimits(float64 dt, StepInfo& inoutInfo) noexcept
    {
        for (usize i = 0; i < BoundaryCount; ++i)
        {
            const BoundaryFace& face = Boundaries[i];
            const BoundaryLocation location = LocateBoundary(face);
            float64& flux = (location.IsU == true ? NextU : NextV)[location.FaceIndex];
            float64 velocity = location.Sign * face.NormalVelocity;
            if (face.NormalVelocity > 0.0)
            {
                flux *= DrainScale[location.CellIndex];
                inoutInfo.RealizedOutflow += location.Sign * flux * (location.IsU == true ? Dy : Dx) * dt;
                const float64 depth = Settings.Depth + Cells[location.CellIndex].Height;
                velocity = depth > 0.0 ? flux / depth : 0.0;
            }
            (location.IsU == true ? U : V)[location.FaceIndex] = velocity;
        }
    }

    [[nodiscard]] bool IsCalm() const noexcept
    {
        // Moving water usually fails within the first few faces, so this costs little until it is nearly calm.
        for (usize i = 0; i < UFaceCount; ++i)
        {
            if (math::Abs(U[i]) > Settings.SettleSpeed)
            {
                return false;
            }
        }
        for (usize i = 0; i < VFaceCount; ++i)
        {
            if (math::Abs(V[i]) > Settings.SettleSpeed)
            {
                return false;
            }
        }
        for (usize i = 0; i < CellCount; ++i)
        {
            if (math::Abs(Cells[i].Height) > Settings.SettleHeight || Cells[i].Foam > MAX_SETTLED_FOAM)
            {
                return false;
            }
        }
        return true;
    }

    /// Stop the field after enough calm. Runs after every substep, so splitting an advance cannot change it.
    void TrySettle(float64 dt) noexcept
    {
        if (Settings.SettleSpeed <= 0.0 || Settings.SettleHeight <= 0.0 || HasPressure == true ||
            HasBoundaryFlow == true)
        {
            return;
        }
        if (IsCalm() == false)
        {
            CalmSeconds = 0.0;
            return;
        }
        CalmSeconds += dt;
        if (CalmSeconds < SETTLE_SECONDS)
        {
            return;
        }
        for (usize i = 0; i < UFaceCount; ++i)
        {
            U[i] = 0.0;
        }
        for (usize i = 0; i < VFaceCount; ++i)
        {
            V[i] = 0.0;
        }
        for (usize i = 0; i < CellCount; ++i)
        {
            Cells[i].Foam = 0.0;
        }
        CalmSeconds = 0.0;
        Active = false;
    }

    void Step(float64 dt, StepInfo& inoutInfo) noexcept
    {
        const float64 damping = math::Exp(-Settings.MomentumDamping * dt);
        const float64 materialScale = math::Exp(-Settings.MaterialDecay * dt);
        const float64 foamScale = math::Exp(-Settings.FoamDecay * dt);
        // Semi-Lagrangian self-advection of staggered momentum, then free-surface
        // pressure. No incompressible projection: divergence must drive height.
        for (usize y = 0; y < Height; ++y)
        {
            for (usize x = 0; x <= Width; ++x)
            {
                const usize index = y * (Width + 1) + x;
                NextU[index] = 0.0;
                if (OpenU(x, y))
                {
                    const Point p{static_cast<float64>(x) * Dx - HalfExtent.X,
                                  (static_cast<float64>(y) + 0.5) * Dy - HalfExtent.Y};
                    const Point back = Departure(p, dt);
                    const float64 advected = GetVelocityX(back);
                    const usize right = CellIndex(x, y), left = CellIndex(x - 1, y);
                    const float64 gradient = (Cells[right].Height - Cells[left].Height +
                                              (Pressure[right] - Pressure[left]) / Settings.Gravity) /
                                             Dx;
                    NextU[index] = math::Clamp((advected - Settings.Gravity * gradient * dt) * damping,
                                               -Settings.MaxSpeed,
                                               Settings.MaxSpeed);
                }
            }
        }
        for (usize y = 0; y <= Height; ++y)
        {
            for (usize x = 0; x < Width; ++x)
            {
                const usize index = y * Width + x;
                NextV[index] = 0.0;
                if (OpenV(x, y))
                {
                    const Point p{(static_cast<float64>(x) + 0.5) * Dx - HalfExtent.X,
                                  static_cast<float64>(y) * Dy - HalfExtent.Y};
                    const Point back = Departure(p, dt);
                    const float64 advected = GetVelocityY(back);
                    const usize top = CellIndex(x, y), bottom = CellIndex(x, y - 1);
                    const float64 gradient = (Cells[top].Height - Cells[bottom].Height +
                                              (Pressure[top] - Pressure[bottom]) / Settings.Gravity) /
                                             Dy;
                    NextV[index] = math::Clamp((advected - Settings.Gravity * gradient * dt) * damping,
                                               -Settings.MaxSpeed,
                                               Settings.MaxSpeed);
                }
            }
        }
        // Passive material and foam are transported by the old velocity, before
        // replacing faces. Displacement stores the backtraced material map.
        for (usize y = 0; y < Height; ++y)
        {
            for (usize x = 0; x < Width; ++x)
            {
                const usize index = CellIndex(x, y);
                NextCells[index] = {};
                if (Solid[index] == 0)
                {
                    const Point p{(static_cast<float64>(x) + 0.5) * Dx - HalfExtent.X,
                                  (static_cast<float64>(y) + 0.5) * Dy - HalfExtent.Y};
                    const Point back = Departure(p, dt);
                    const Cell material = Material(back);
                    auto& next = NextCells[index];
                    next.DisplacementX = math::Clamp((material.DisplacementX + p.X - back.X) * materialScale,
                                                     -MAX_DISPLACEMENT,
                                                     MAX_DISPLACEMENT);
                    next.DisplacementY = math::Clamp((material.DisplacementY + p.Y - back.Y) * materialScale,
                                                     -MAX_DISPLACEMENT,
                                                     MAX_DISPLACEMENT);
                    const float64 hx = (Cells[CellIndex(math::Min(x + 1, Width - 1), y)].Height -
                                        Cells[CellIndex(x > 0 ? x - 1 : x, y)].Height) /
                                       (2.0 * Dx);
                    const float64 hy = (Cells[CellIndex(x, math::Min(y + 1, Height - 1))].Height -
                                        Cells[CellIndex(x, y > 0 ? y - 1 : y)].Height) /
                                       (2.0 * Dy);
                    const float64 breaking = math::Max(math::Sqrt(hx * hx + hy * hy) - 0.25, 0.0) * 2.0;
                    const float64 source = math::Max(-Divergence(x, y) - 0.08, 0.0) * 0.3 + breaking;
                    next.Foam = math::Clamp(material.Foam * foamScale + source * dt, 0.0, 1.0);
                }
            }
        }
        for (usize i = 0; i < UFaceCount; ++i)
        {
            U[i] = NextU[i];
        }
        for (usize i = 0; i < VFaceCount; ++i)
        {
            V[i] = NextV[i];
        }
        for (usize y = 0; y < Height; ++y)
        {
            for (usize x = 0; x <= Width; ++x)
            {
                const usize i = y * (Width + 1) + x;
                NextU[i] =
                    OpenU(x, y) ? U[i] * (Settings.Depth + Cells[CellIndex(U[i] > 0.0 ? x - 1 : x, y)].Height) : 0.0;
            }
        }
        for (usize y = 0; y <= Height; ++y)
        {
            for (usize x = 0; x < Width; ++x)
            {
                const usize i = y * Width + x;
                NextV[i] =
                    OpenV(x, y) ? V[i] * (Settings.Depth + Cells[CellIndex(x, V[i] > 0.0 ? y - 1 : y)].Height) : 0.0;
            }
        }
        WriteBoundaryFluxes(dt, inoutInfo);
        for (usize y = 0; y < Height; ++y)
        {
            for (usize x = 0; x < Width; ++x)
            {
                const usize i = CellIndex(x, y);
                const float64 outgoing =
                    (math::Max(-NextU[y * (Width + 1) + x], 0.0) + math::Max(NextU[y * (Width + 1) + x + 1], 0.0)) /
                        Dx +
                    (math::Max(-NextV[y * Width + x], 0.0) + math::Max(NextV[(y + 1) * Width + x], 0.0)) / Dy;
                const float64 available = math::Max(Settings.Depth + Cells[i].Height - Settings.MinimumDepth, 0.0);
                DrainScale[i] = outgoing > 0.0 ? math::Min(1.0, available / (dt * outgoing)) : 1.0;
            }
        }
        for (usize y = 0; y < Height; ++y)
        {
            for (usize x = 1; x < Width; ++x)
            {
                const usize i = y * (Width + 1) + x;
                NextU[i] *= DrainScale[CellIndex(NextU[i] > 0.0 ? x - 1 : x, y)];
            }
        }
        for (usize y = 1; y < Height; ++y)
        {
            for (usize x = 0; x < Width; ++x)
            {
                const usize i = y * Width + x;
                NextV[i] *= DrainScale[CellIndex(x, NextV[i] > 0.0 ? y - 1 : y)];
            }
        }
        ApplyBoundaryLimits(dt, inoutInfo);
        for (usize y = 0; y < Height; ++y)
        {
            for (usize x = 0; x < Width; ++x)
            {
                const usize i = CellIndex(x, y);
                if (Solid[i] == 0)
                {
                    NextCells[i].Height =
                        Cells[i].Height - dt * ((NextU[y * (Width + 1) + x + 1] - NextU[y * (Width + 1) + x]) / Dx +
                                                (NextV[(y + 1) * Width + x] - NextV[y * Width + x]) / Dy);
                }
            }
        }
        for (usize i = 0; i < CellCount; ++i)
        {
            Cells[i] = NextCells[i];
        }
    }
};

namespace
{
[[nodiscard]] bool Valid(const Config& c) noexcept
{
    return c.Width >= 4 && c.Width <= 256 && c.Height >= 4 && c.Height <= 256 && math::IsFinite(c.HalfExtent.X) &&
           math::IsFinite(c.HalfExtent.Y) && c.HalfExtent.X >= 0.01 && c.HalfExtent.X <= 1000.0 &&
           c.HalfExtent.Y >= 0.01 && c.HalfExtent.Y <= 1000.0 && math::IsFinite(c.Depth) && c.Depth >= 0.01 &&
           c.Depth <= 1000.0 && math::IsFinite(c.Gravity) && c.Gravity > 0.0 && c.Gravity <= 1000.0 &&
           math::IsFinite(c.MaxSpeed) && c.MaxSpeed > 0.0 && c.MaxSpeed <= 1000.0 && math::IsFinite(c.MaxPressure) &&
           c.MaxPressure > 0.0 && c.MaxPressure <= 1e6 && math::IsFinite(c.MinimumDepth) && c.MinimumDepth > 0.0 &&
           c.MinimumDepth <= c.Depth && math::IsFinite(c.MomentumDamping) && c.MomentumDamping >= 0.0 &&
           c.MomentumDamping <= 1000.0 && math::IsFinite(c.FoamDecay) && c.FoamDecay >= 0.0 && c.FoamDecay <= 1000.0 &&
           math::IsFinite(c.MaterialDecay) && c.MaterialDecay >= 0.0 && c.MaterialDecay <= 1000.0 &&
           c.MaxSubsteps > 0 && c.MaxSubsteps <= MAX_CONFIGURED_SUBSTEPS && math::IsFinite(c.SettleSpeed) &&
           c.SettleSpeed >= 0.0 && c.SettleSpeed <= c.MaxSpeed && math::IsFinite(c.SettleHeight) &&
           c.SettleHeight >= 0.0 && c.SettleHeight <= c.Depth;
}
} // namespace

Field::~Field() noexcept
{
    delete mStorage;
}
Field::Field(Field&& other) noexcept : mStorage(other.mStorage)
{
    other.mStorage = nullptr;
}
Field& Field::operator=(Field&& other) noexcept
{
    if (this != &other)
    {
        delete mStorage;
        mStorage = other.mStorage;
        other.mStorage = nullptr;
    }
    return *this;
}
bool Field::IsReady() const noexcept
{
    return mStorage != nullptr;
}
bool Field::IsActive() const noexcept
{
    return mStorage != nullptr && mStorage->Active;
}
Config Field::GetConfig() const noexcept
{
    return mStorage != nullptr ? mStorage->Settings : Config{};
}

Status Field::TryInitialize(const Config& config) noexcept
{
    if (Valid(config) == false)
    {
        return Status::InvalidArgument;
    }
    if (mStorage == nullptr || mStorage->Width != config.Width || mStorage->Height != config.Height)
    {
        auto* candidate = new (std::nothrow) Storage;
        if (candidate == nullptr)
        {
            return Status::AllocationFailure;
        }
        candidate->Width = config.Width;
        candidate->Height = config.Height;
        candidate->CellCount = config.Width * config.Height;
        candidate->UFaceCount = (config.Width + 1) * config.Height;
        candidate->VFaceCount = config.Width * (config.Height + 1);
        if (candidate->U.TryResize(candidate->UFaceCount) == false ||
            candidate->NextU.TryResize(candidate->UFaceCount) == false ||
            candidate->V.TryResize(candidate->VFaceCount) == false ||
            candidate->NextV.TryResize(candidate->VFaceCount) == false ||
            candidate->Cells.TryResize(candidate->CellCount) == false ||
            candidate->NextCells.TryResize(candidate->CellCount) == false ||
            candidate->Solid.TryResize(candidate->CellCount) == false ||
            candidate->Pressure.TryResize(candidate->CellCount) == false ||
            candidate->DrainScale.TryResize(candidate->CellCount) == false ||
            candidate->Boundaries.TryResize(2 * (config.Width + config.Height)) == false)
        {
            delete candidate;
            return Status::AllocationFailure;
        }
        delete mStorage;
        mStorage = candidate;
    }
    auto& s = *mStorage;
    s.Settings = config;
    s.HalfExtent = config.HalfExtent;
    s.Dx = config.HalfExtent.X * 2.0 / static_cast<float64>(config.Width);
    s.Dy = config.HalfExtent.Y * 2.0 / static_cast<float64>(config.Height);
    return TryReset();
}

Status Field::TryReset(std::span<const uint8> solids, std::span<const CellState> initial) noexcept
{
    if (IsReady() == false)
    {
        return Status::NotReady;
    }
    auto& s = *mStorage;
    if ((solids.empty() == false && solids.size() != s.CellCount) ||
        (initial.empty() == false && initial.size() != s.CellCount))
    {
        return Status::InvalidArgument;
    }
    for (const auto& c : initial)
    {
        if (math::IsFinite(c.Height) == false || c.Height + s.Settings.Depth < s.Settings.MinimumDepth ||
            math::Abs(c.Height) > s.Settings.Depth * MAX_INITIAL_HEIGHT_DEPTHS || math::IsFinite(c.Foam) == false ||
            c.Foam < 0.0 || c.Foam > 1.0 || math::IsFinite(c.DisplacementX) == false ||
            math::Abs(c.DisplacementX) > MAX_DISPLACEMENT || math::IsFinite(c.DisplacementY) == false ||
            math::Abs(c.DisplacementY) > MAX_DISPLACEMENT)
        {
            return Status::InvalidArgument;
        }
    }
    s.BoundaryCount = 0;
    s.Active = false;
    s.HasPressure = false;
    s.HasBoundaryFlow = false;
    s.CalmSeconds = 0.0;
    for (usize i = 0; i < s.UFaceCount; ++i)
    {
        s.U[i] = 0.0;
    }
    for (usize i = 0; i < s.VFaceCount; ++i)
    {
        s.V[i] = 0.0;
    }
    for (usize i = 0; i < s.CellCount; ++i)
    {
        s.Solid[i] = solids.empty() ? 0 : solids[i];
        s.Cells[i] = initial.empty() || s.Solid[i] != 0 ? CellState{} : initial[i];
        s.Pressure[i] = 0.0;
        const auto& c = s.Cells[i];
        s.Active |= c.Height != 0.0 || c.Foam != 0.0 || c.DisplacementX != 0.0 || c.DisplacementY != 0.0;
    }
    return Status::Success;
}

Status Field::TrySetVelocity(std::span<const float64> u, std::span<const float64> v) noexcept
{
    if (IsReady() == false)
    {
        return Status::NotReady;
    }
    auto& s = *mStorage;
    if (u.size() != s.UFaceCount || v.size() != s.VFaceCount)
    {
        return Status::InvalidArgument;
    }
    for (const auto values : {u, v})
    {
        for (const auto value : values)
        {
            if (math::IsFinite(value) == false || math::Abs(value) > s.Settings.MaxSpeed)
            {
                return Status::InvalidArgument;
            }
        }
    }
    for (usize y = 0; y < s.Height; ++y)
    {
        for (usize x = 0; x <= s.Width; ++x)
        {
            const usize i = y * (s.Width + 1) + x;
            s.U[i] = s.OpenU(x, y) ? u[i] : 0.0;
            s.Active |= s.U[i] != 0.0;
        }
    }
    for (usize y = 0; y <= s.Height; ++y)
    {
        for (usize x = 0; x < s.Width; ++x)
        {
            const usize i = y * s.Width + x;
            s.V[i] = s.OpenV(x, y) ? v[i] : 0.0;
            s.Active |= s.V[i] != 0.0;
        }
    }
    s.CalmSeconds = 0.0;
    s.SetBoundaryVelocity();
    return Status::Success;
}

Status Field::TrySetBoundaryFaces(foundation::BorrowedView<const BoundaryFace> faces) noexcept
{
    if (IsReady() == false)
    {
        return Status::NotReady;
    }
    Storage& storage = *mStorage;
    if (faces.IsValid() == false || faces.GetSize() > storage.Boundaries.GetSize())
    {
        return Status::InvalidArgument;
    }
    const Config& settings = storage.Settings;
    for (usize i = 0; i < faces.GetSize(); ++i)
    {
        const BoundaryFace& face = faces[i];
        const bool isU = face.Side == BoundarySide::West || face.Side == BoundarySide::East;
        const bool isV = face.Side == BoundarySide::South || face.Side == BoundarySide::North;
        if ((isU == false && isV == false) || face.Index >= (isU == true ? storage.Height : storage.Width) ||
            math::IsFinite(face.NormalVelocity) == false || math::Abs(face.NormalVelocity) > settings.MaxSpeed ||
            math::IsFinite(face.ExteriorDepth) == false || face.ExteriorDepth < settings.MinimumDepth ||
            face.ExteriorDepth > settings.Depth * (1.0 + MAX_INITIAL_HEIGHT_DEPTHS))
        {
            return Status::InvalidArgument;
        }
        if (storage.Solid[storage.LocateBoundary(face).CellIndex] != 0)
        {
            return Status::SolidCell;
        }
        for (usize j = 0; j < i; ++j)
        {
            if (faces[j].Side == face.Side && faces[j].Index == face.Index)
            {
                return Status::InvalidArgument;
            }
        }
    }
    for (usize i = 0; i < storage.BoundaryCount; ++i)
    {
        const Storage::BoundaryLocation location = storage.LocateBoundary(storage.Boundaries[i]);
        (location.IsU == true ? storage.U : storage.V)[location.FaceIndex] = 0.0;
    }
    storage.BoundaryCount = faces.GetSize();
    storage.HasBoundaryFlow = false;
    storage.CalmSeconds = 0.0;
    for (usize i = 0; i < faces.GetSize(); ++i)
    {
        storage.Boundaries[i] = faces[i];
        storage.HasBoundaryFlow |= faces[i].NormalVelocity != 0.0;
    }
    storage.Active |= storage.HasBoundaryFlow;
    storage.SetBoundaryVelocity();
    return Status::Success;
}

Status Field::TrySetPressure(std::span<const float64> pressure) noexcept
{
    if (IsReady() == false)
    {
        return Status::NotReady;
    }
    auto& s = *mStorage;
    if (pressure.empty() == false && pressure.size() != s.CellCount)
    {
        return Status::InvalidArgument;
    }
    for (const auto value : pressure)
    {
        if (math::IsFinite(value) == false || math::Abs(value) > s.Settings.MaxPressure)
        {
            return Status::InvalidArgument;
        }
    }
    s.HasPressure = false;
    for (usize i = 0; i < s.CellCount; ++i)
    {
        s.Pressure[i] = pressure.empty() || s.Solid[i] != 0 ? 0.0 : pressure[i];
        s.HasPressure |= s.Pressure[i] != 0.0;
    }
    s.Active |= s.HasPressure;
    s.CalmSeconds = 0.0;
    return Status::Success;
}

Status Field::TryAddStroke(const Stroke& stroke) noexcept
{
    if (IsReady() == false)
    {
        return Status::NotReady;
    }
    auto& s = *mStorage;
    if (math::IsFinite(stroke.Radius) == false || stroke.Radius < MIN_STROKE_EXTENT ||
        stroke.Radius > MAX_STROKE_EXTENT || math::IsFinite(stroke.Spacing) == false ||
        stroke.Spacing < MIN_STROKE_EXTENT || stroke.Spacing > MAX_STROKE_EXTENT ||
        math::IsFinite(stroke.Strength) == false || math::Abs(stroke.Strength) > MAX_STROKE_STRENGTH ||
        math::IsFinite(stroke.Start.X) == false || math::IsFinite(stroke.Start.Y) == false ||
        math::IsFinite(stroke.End.X) == false || math::IsFinite(stroke.End.Y) == false)
    {
        return Status::InvalidArgument;
    }
    if (math::Abs(stroke.Start.X) >= s.HalfExtent.X || math::Abs(stroke.Start.Y) >= s.HalfExtent.Y ||
        math::Abs(stroke.End.X) >= s.HalfExtent.X || math::Abs(stroke.End.Y) >= s.HalfExtent.Y)
    {
        return Status::OutsideDomain;
    }
    if (s.Wet(stroke.Start) == false || s.Wet(stroke.End) == false)
    {
        return Status::SolidCell;
    }
    const Point segment{stroke.End.X - stroke.Start.X, stroke.End.Y - stroke.Start.Y};
    const float64 distance = math::Sqrt(segment.X * segment.X + segment.Y * segment.Y);
    if (distance == 0.0)
    {
        return Status::InvalidArgument;
    }
    const float64 brushCount = math::Ceil(distance / stroke.Spacing);
    if (brushCount > 8192.0)
    {
        return Status::WorkLimit;
    }
    if (s.ClearSegment(stroke.Start, stroke.End) == false)
    {
        return Status::SolidCell;
    }
    const auto steps = static_cast<usize>(brushCount);
    const Point impulse{segment.X * stroke.Strength / static_cast<float64>(steps),
                        segment.Y * stroke.Strength / static_cast<float64>(steps)};
    for (usize i = 0; i < steps; ++i)
    {
        const float64 t = (static_cast<float64>(i) + 0.5) / static_cast<float64>(steps);
        const Point p{stroke.Start.X + segment.X * t, stroke.Start.Y + segment.Y * t};
        const auto weight = [&](float64 x, float64 y) noexcept {
            const float64 q = ((x - p.X) * (x - p.X) + (y - p.Y) * (y - p.Y)) / (stroke.Radius * stroke.Radius);
            return q < 1.0 ? (1.0 - q) * (1.0 - q) : 0.0;
        };
        const auto lower = [](float64 coordinate, float64 spacing, usize limit) noexcept {
            return static_cast<usize>(
                math::Clamp(math::Floor(coordinate / spacing) - 1.0, 0.0, static_cast<float64>(limit)));
        };
        const auto upper = [](float64 coordinate, float64 spacing, usize limit) noexcept {
            return static_cast<usize>(
                math::Clamp(math::Ceil(coordinate / spacing) + 1.0, 0.0, static_cast<float64>(limit)));
        };
        const auto x0 = lower(p.X + s.HalfExtent.X - stroke.Radius, s.Dx, s.Width);
        const auto y0 = lower(p.Y + s.HalfExtent.Y - stroke.Radius, s.Dy, s.Height);
        const auto x1 = upper(p.X + s.HalfExtent.X + stroke.Radius, s.Dx, s.Width);
        const auto y1 = upper(p.Y + s.HalfExtent.Y + stroke.Radius, s.Dy, s.Height);
        for (usize y = y0; y < y1; ++y)
        {
            for (usize x = math::Max(x0, usize{1}); x < x1; ++x)
            {
                if (s.OpenU(x, y))
                {
                    auto& u = s.U[y * (s.Width + 1) + x];
                    u = math::Clamp(u + impulse.X * weight(static_cast<float64>(x) * s.Dx - s.HalfExtent.X,
                                                           (static_cast<float64>(y) + 0.5) * s.Dy - s.HalfExtent.Y),
                                    -s.Settings.MaxSpeed,
                                    s.Settings.MaxSpeed);
                }
            }
        }
        for (usize y = math::Max(y0, usize{1}); y < y1; ++y)
        {
            for (usize x = x0; x < x1; ++x)
            {
                if (s.OpenV(x, y))
                {
                    auto& v = s.V[y * s.Width + x];
                    v = math::Clamp(v + impulse.Y * weight((static_cast<float64>(x) + 0.5) * s.Dx - s.HalfExtent.X,
                                                           static_cast<float64>(y) * s.Dy - s.HalfExtent.Y),
                                    -s.Settings.MaxSpeed,
                                    s.Settings.MaxSpeed);
                }
            }
        }
    }
    s.Active |= stroke.Strength != 0.0;
    s.CalmSeconds = 0.0;
    return Status::Success;
}

Status Field::TryGetStepLimit(float64& seconds) const noexcept
{
    if (IsReady() == false)
    {
        return Status::NotReady;
    }
    const auto& s = *mStorage;
    float64 depth = s.Settings.Depth;
    for (usize i = 0; i < s.CellCount; ++i)
    {
        depth = math::Max(depth, s.Settings.Depth + s.Cells[i].Height);
    }
    seconds = 0.3 * math::Min(s.Dx, s.Dy) / (s.Settings.MaxSpeed + math::Sqrt(s.Settings.Gravity * depth));
    return Status::Success;
}
Status Field::TryAdvance(float64 seconds, StepInfo& info) noexcept
{
    if (IsReady() == false)
    {
        return Status::NotReady;
    }
    if (math::IsFinite(seconds) == false || seconds < 0.0 || seconds > MAX_ADVANCE_SECONDS)
    {
        return Status::InvalidArgument;
    }
    info = {};
    if (IsActive() == false)
    {
        info.AdvancedSeconds = seconds;
        return Status::Success;
    }
    while (info.AdvancedSeconds < seconds)
    {
        if (info.Substeps == mStorage->Settings.MaxSubsteps)
        {
            return Status::WorkLimit;
        }
        float64 limit = 0.0;
        (void)TryGetStepLimit(limit);
        const float64 remaining = seconds - info.AdvancedSeconds;
        const float64 dt = math::Min(remaining, limit);
        mStorage->Step(dt, info);
        mStorage->TrySettle(dt);
        ++info.Substeps;
        info.AdvancedSeconds = dt == remaining || IsActive() == false ? seconds : info.AdvancedSeconds + dt;
    }
    return Status::Success;
}

Status Field::TrySample(Point world, Sample& output) const noexcept
{
    if (IsReady() == false)
    {
        return Status::NotReady;
    }
    if (math::IsFinite(world.X) == false || math::IsFinite(world.Y) == false)
    {
        return Status::InvalidArgument;
    }
    const auto& s = *mStorage;
    if (math::Abs(world.X) >= s.HalfExtent.X || math::Abs(world.Y) >= s.HalfExtent.Y)
    {
        return Status::OutsideDomain;
    }
    if (s.Wet(world) == false)
    {
        return Status::SolidCell;
    }
    const auto velocity = s.Velocity(world);
    const auto cell = s.Material(world);
    const auto x = static_cast<usize>((world.X + s.HalfExtent.X) / s.Dx);
    const auto y = static_cast<usize>((world.Y + s.HalfExtent.Y) / s.Dy);
    output = {velocity.X,
              velocity.Y,
              cell.Height,
              cell.Foam,
              cell.DisplacementX,
              cell.DisplacementY,
              s.Curl(world),
              s.Divergence(x, y)};
    return Status::Success;
}
bool Field::IsFluid(usize x, usize y) const noexcept
{
    return IsReady() && mStorage->Fluid(x, y);
}
CellState Field::GetCell(usize x, usize y) const noexcept
{
    return IsFluid(x, y) ? mStorage->Cells[mStorage->CellIndex(x, y)] : CellState{};
}
Diagnostics Field::GetDiagnostics() const noexcept
{
    Diagnostics result;
    if (IsReady() == false)
    {
        return result;
    }
    const auto& s = *mStorage;
    // Sustained inflow can exceed any bound based on the initial water volume.
    bool hasWater = false;
    for (usize y = 0; y < s.Height; ++y)
    {
        for (usize x = 0; x < s.Width; ++x)
        {
            if (s.Fluid(x, y) == false)
            {
                continue;
            }
            const Point p{(static_cast<float64>(x) + 0.5) * s.Dx - s.HalfExtent.X,
                          (static_cast<float64>(y) + 0.5) * s.Dy - s.HalfExtent.Y};
            const auto velocity = s.Velocity(p);
            const float64 height = s.Cells[s.CellIndex(x, y)].Height;
            result.Energy += (s.Settings.Depth * (velocity.X * velocity.X + velocity.Y * velocity.Y) +
                              s.Settings.Gravity * height * height) *
                             0.5 * s.Dx * s.Dy;
            result.MaxCurl = math::Max(result.MaxCurl, math::Abs(s.Curl(p)));
            result.MaxDivergence = math::Max(result.MaxDivergence, math::Abs(s.Divergence(x, y)));
            result.MaxHeight = math::Max(result.MaxHeight, math::Abs(height));
            result.IntegratedHeight += height * s.Dx * s.Dy;
            const float64 depth = s.Settings.Depth + height;
            result.MinDepth = hasWater == true ? math::Min(result.MinDepth, depth) : depth;
            hasWater = true;
        }
    }
    return result;
}
} // namespace ludus::physics::fluid
