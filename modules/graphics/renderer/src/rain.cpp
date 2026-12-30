#include <ludus/graphics/renderer/rain.hpp>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/random.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/status.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
constexpr float32 FALL_METRES_PER_SECOND = 8;
constexpr float32 TILE_METRES = RAIN_PERIOD_SECONDS * FALL_METRES_PER_SECOND;
constexpr float32 SNOW_FALL_METRES_PER_SECOND = TILE_METRES / SNOW_PERIOD_SECONDS;
constexpr float32 FLAKE_HALF_WIDTH_METRES = 0.014F;
constexpr float32 FLAKE_EXPOSURE_SECONDS = 0.012F;
constexpr math::Vector4 FLAKE_COLOR{0.81F, 0.84F, 0.88F, 0.9F};
constexpr float32 SHUTTER_SECONDS = 0.024F;
constexpr float32 HALF_WIDTH_METRES = 0.007F;
constexpr float32 IMPACT_RADIUS_METRES = 0.045F;
constexpr float32 IMPACT_OFFSET_METRES = 0.012F;
constexpr float32 MAX_DRIFT_METRES_PER_SECOND = 12;
constexpr math::Vector4 STREAK_COLOR{0.19F, 0.23F, 0.26F, 0.32F};
constexpr math::Vector4 SPLASH_COLOR{0.27F, 0.31F, 0.34F, 0.4F};

bool IsFraction(float32 value) noexcept
{
    return value >= 0 && value <= 1;
}

bool IsOverRoof(math::Vector4 boundsWorld, float32 xWorld, float32 zWorld) noexcept
{
    return xWorld >= boundsWorld.X && xWorld < boundsWorld.Z && zWorld >= boundsWorld.Y && zWorld < boundsWorld.W;
}

// Thanks to Emilio López, "The Rendering of Middle Earth: Shadow of Mordor", Rain,
// https://www.elopezr.com/the-rendering-of-middle-earth-shadow-of-mordor/#:~:text=To%20avoid%20rain%20leaking
// Compare its one-height-per-texel approach with the authored rectangle. This CPU point-sampled texture covers
// a single roof and one metre of margin on each side. Only the two possible heights need encoding.
struct RainHeightMap final
{
    static constexpr usize SIDE = 16;
    static constexpr float32 MARGIN_METRES = 1;
    StaticArray<uint8, SIDE * SIDE> Texels;
    math::Vector2 OriginWorld{};
    math::Vector2 TexelSizeWorld{};

    void Build(math::Vector4 boundsWorld) noexcept
    {
        OriginWorld = {boundsWorld.X - MARGIN_METRES, boundsWorld.Y - MARGIN_METRES};
        TexelSizeWorld = {(boundsWorld.Z + MARGIN_METRES - OriginWorld.X) / SIDE,
                          (boundsWorld.W + MARGIN_METRES - OriginWorld.Y) / SIDE};
        for (usize z = 0; z < SIDE; ++z)
        {
            for (usize x = 0; x < SIDE; ++x)
            {
                Texels[z * SIDE + x] =
                    IsOverRoof(boundsWorld,
                               OriginWorld.X + (static_cast<float32>(x) + 0.5F) * TexelSizeWorld.X,
                               OriginWorld.Y + (static_cast<float32>(z) + 0.5F) * TexelSizeWorld.Y) == true
                        ? 1
                        : 0;
            }
        }
    }

    [[nodiscard]] bool Covers(float32 xWorld, float32 zWorld) const noexcept
    {
        const float32 u = (xWorld - OriginWorld.X) / TexelSizeWorld.X;
        const float32 v = (zWorld - OriginWorld.Y) / TexelSizeWorld.Y;
        return u >= 0 && v >= 0 && u < SIDE && v < SIDE &&
               Texels[static_cast<usize>(v) * SIDE + static_cast<usize>(u)] != 0;
    }
};

// Repeat a stationary World tile about the eye. A small camera move never drags the rain along with it.
float32 WrapNear(float32 position, float32 center) noexcept
{
    return position - TILE_METRES * static_cast<float32>(
                                        math::Floor(static_cast<float64>((position - center) / TILE_METRES + 0.5F)));
}
} // namespace

// Thanks to Waylon Brinck, "The Technical Art of Uncharted 4", SIGGRAPH 2016, slides 59–66,
// https://advances.realtimerendering.com/other/2016/naughty_dog/index.html for the staged porous response.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): film, then material
WetSurfaceResponse ComputeWetSurfaceResponse(float32 wetness, float32 porosity) noexcept
{
    constexpr float32 DARKEN_END = 0.35F;
    constexpr float32 SMOOTHING_START = 0.2F;
    constexpr float32 FILM_START = 0.25F;
    constexpr float32 FILM_END = 0.5F;
    constexpr float32 NORMAL_FADE_START = 0.45F;
    constexpr float32 NORMAL_FADE_END = 0.95F;
    constexpr float32 PUDDLE_START = 0.98F;
    static_assert(PUDDLE_START >= NORMAL_FADE_END);
    LUDUS_ASSERT(IsFraction(wetness) == true && IsFraction(porosity) == true);
    const auto ramp = [wetness](float32 start, float32 end) noexcept {
        return math::Clamp((wetness - start) / (end - start), 0.0F, 1.0F);
    };
    return
    {
        .Darkening = porosity * ramp(0, DARKEN_END),
        .Smoothing = ramp(SMOOTHING_START, 1),
        .WaterInterface = ramp(FILM_START, FILM_END),
        .NormalFade = ramp(NORMAL_FADE_START, NORMAL_FADE_END),
        .Puddle = ramp(PUDDLE_START, 1),
    };
}

bool IsValidRain(const RainDescription& rain) noexcept
{
    const math::Vector4 bounds = rain.RoofBoundsWorld;
    const math::Vector3 extent = rain.ReceiverMaximumWorld - rain.ReceiverMinimumWorld;
    return IsFraction(rain.Intensity) == true && IsFraction(rain.Wetness) == true &&
           IsFraction(rain.SnowFraction) == true && IsFraction(rain.SnowCover) == true && rain.SnowPhaseSeconds >= 0 &&
           rain.SnowPhaseSeconds < SNOW_PERIOD_SECONDS && IsFraction(rain.Porosity) == true &&
           IsFraction(rain.ReceiverWetness) == true && rain.PhaseSeconds >= 0 &&
           rain.PhaseSeconds < RAIN_PERIOD_SECONDS && math::IsFinite(rain.WindWorld) == true &&
           math::IsFinite(rain.GroundYWorld) == true && math::IsFinite(rain.RoofYWorld) == true &&
           math::IsFinite(bounds) == true &&
           (bounds == math::Vector4{} ||
            (bounds.X < bounds.Z && bounds.Y < bounds.W && rain.RoofYWorld > rain.GroundYWorld)) &&
           math::IsFinite(extent) == true &&
           (extent == math::Vector3{} || (extent.X > 0 && extent.Y > 0 && extent.Z > 0));
}

uint32 GetRainParticleCount(const RainDescription& rain) noexcept
{
    if (IsFraction(rain.Intensity) == false)
    {
        return 0;
    }
    const float64 count = static_cast<float64>(rain.Intensity) * MAX_RAIN_PARTICLES;
    return math::Min(rain.ParticleBudget, static_cast<uint32>(math::Floor(count + 0.5)));
}

usize BuildRainRibbons(const RainDescription& rain,
                       math::Vector3 eyeWorld,
                       BorrowedView<WorldGridLine> outLines) noexcept
{
    if (IsValidRain(rain) == false || outLines.IsValid() == false || math::IsFinite(eyeWorld) == false)
    {
        return 0;
    }
    const uint32 count = GetRainParticleCount(rain);
    if (count == 0)
    {
        return 0;
    }
    RainHeightMap heights;
    const bool hasRoof = rain.RoofBoundsWorld != math::Vector4{};
    if (hasRoof == true && rain.ShouldSampleHeightMap == true)
    {
        heights.Build(rain.RoofBoundsWorld);
    }
    const math::Vector3 rainVelocityWorld{
        math::Clamp(rain.WindWorld.X, -MAX_DRIFT_METRES_PER_SECOND, MAX_DRIFT_METRES_PER_SECOND),
        -FALL_METRES_PER_SECOND,
        math::Clamp(rain.WindWorld.Y, -MAX_DRIFT_METRES_PER_SECOND, MAX_DRIFT_METRES_PER_SECOND)};
    const math::Vector3 snowVelocityWorld{rainVelocityWorld.X, -SNOW_FALL_METRES_PER_SECOND, rainVelocityWorld.Z};
    math::RandomStream stream;
    // Interleave phases so even a reduced budget samples the mixture without changing the seeded positions.
    float32 snowShare = 0.5F;
    usize written = 0;
    for (uint32 i = 0; i < count && written < outLines.GetSize(); ++i)
    {
        const float32 x = stream.NextFloat01() * TILE_METRES;
        const float32 y = stream.NextFloat01() * TILE_METRES;
        const float32 z = stream.NextFloat01() * TILE_METRES;
        snowShare += rain.SnowFraction;
        const bool isFlake = snowShare >= 1;
        snowShare -= isFlake == true ? 1.0F : 0.0F;
        const math::Vector3 velocityWorld = isFlake == true ? snowVelocityWorld : rainVelocityWorld;
        const float32 fallSpeed = -velocityWorld.Y;
        const float32 phase = isFlake == true ? rain.SnowPhaseSeconds : rain.PhaseSeconds;
        const float32 height = WrapNear(y - fallSpeed * phase, eyeWorld.Y);
        const float32 fallTime = (TILE_METRES - height) / fallSpeed;
        const math::Vector3 headWorld{WrapNear(x + velocityWorld.X * fallTime, eyeWorld.X),
                                      height,
                                      WrapNear(z + velocityWorld.Z * fallTime, eyeWorld.Z)};
        const float32 roofTime = (height - rain.RoofYWorld) / fallSpeed;
        const math::Vector3 roofWorld = headWorld + velocityWorld * roofTime;
        const auto isCovered = [&](math::Vector3 positionWorld) noexcept {
            return hasRoof == true && (rain.ShouldSampleHeightMap == true
                                           ? heights.Covers(positionWorld.X, positionWorld.Z)
                                           : IsOverRoof(rain.RoofBoundsWorld, positionWorld.X, positionWorld.Z));
        };
        const bool hasRoofImpact = isCovered(roofWorld) == true;
        const float32 receiverY = hasRoofImpact == true ? rain.RoofYWorld : rain.GroundYWorld;
        const float32 timeToImpact = (height - receiverY) / fallSpeed;
        if (timeToImpact < (isFlake == true ? 0 : -SHUTTER_SECONDS))
        {
            continue;
        }
        const math::Vector3 tailWorld =
            headWorld - velocityWorld * (isFlake == true ? FLAKE_EXPOSURE_SECONDS : SHUTTER_SECONDS);
        math::Vector3 impactWorld = headWorld + velocityWorld * timeToImpact;
        impactWorld.Y = receiverY;
        const math::Vector3 endWorld = timeToImpact < 0 ? impactWorld : headWorld;
        // A crosswind can carry an unblocked trajectory into the sheltered volume below the eave.
        // Suppress that segment as well as trajectories intercepted at the top of the roof.
        if (endWorld.Y < rain.RoofYWorld && isCovered(endWorld) == true)
        {
            continue;
        }
        if (timeToImpact < 0)
        {
            const math::Vector3 centerWorld = impactWorld + math::Vector3{0, IMPACT_OFFSET_METRES, 0};
            const math::Vector3 radiusWorld{IMPACT_RADIUS_METRES, 0, 0};
            outLines[written++] = {centerWorld - radiusWorld,
                                   centerWorld + radiusWorld,
                                   {0, IMPACT_OFFSET_METRES, 0},
                                   SPLASH_COLOR};
            continue;
        }
        if (tailWorld.Y < rain.RoofYWorld && isCovered(tailWorld) == true)
        {
            continue;
        }
        math::Vector3 acrossWorld;
        if (math::TryNormalize(math::Cross(velocityWorld, eyeWorld - headWorld), acrossWorld) ==
            math::MathStatus::Success)
        {
            const float32 width = isFlake == true ? FLAKE_HALF_WIDTH_METRES : HALF_WIDTH_METRES;
            outLines[written++] = {tailWorld,
                                   headWorld,
                                   acrossWorld * width,
                                   isFlake == true ? FLAKE_COLOR : STREAK_COLOR};
        }
    }
    return written;
}
} // namespace ludus::graphics::renderer
