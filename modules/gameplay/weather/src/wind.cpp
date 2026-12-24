// Shared analytic wind: integer codes for gameplay and a binary32 snapshot of the same tick for presentation.
//
// Thanks to Rupert Renard, "Wind Simulation in God of War", GDC 2019
// (https://media.gdcvault.com/gdc2019/presentations/Renard_Rupert_Wind_Simulation.pdf), for treating directional and
// radial motors with bounded falloff as separate inputs that sum into one wind. Ludus keeps only that decomposition:
// it evaluates the sources analytically and has no advected or diffused volume.
//
// Thanks to Mikio Shinya and Alain Fournier, "Stochastic Motion - Motion Under the Influence of Wind", Eurographics
// '92, sections 3.1-3.3, pages 121-122 (https://diglib.eg.org/items/53db8ff0-dd78-4763-b4dd-c16930ee8b20), for relating
// the gusts at separated points by the travel of the air, so that a point downwind sees the same gust later. Ludus uses
// one deterministic travelling pulse instead of their stochastic spectrum.
#include <ludus/gameplay/weather/wind.h>

#include "internal/weather_resolve.h"
#include "internal/wind_resolve.h"

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::gameplay::weather
{
namespace
{
namespace format = weather_format;
using format::WeatherChannel;
using format::WeatherChannelCodes;
using format::WindProfileRecord;
using format::WindSourceKind;
using format::WindSourceRecord;
using foundation::float32;
using foundation::math::Vector3;
using foundation::math::Vector3d;

/// Smoothstep is 3t^2 - 2t^3.
constexpr int64 SMOOTHSTEP_QUADRATIC_FACTOR = 3;
/// Fraction bits of the gust pulse; three factors of the smoothstep then fit int64.
constexpr uint32 PULSE_BITS = 20;
constexpr int64 PULSE_ONE = int64{1} << PULSE_BITS;
/// Bits of a phase in units of 2^-64 turns.
constexpr uint32 PHASE_BITS = 64;
/// Radial directions are normalized with this many fraction bits per millimetre of distance.
constexpr uint32 RADIAL_DISTANCE_BITS = 8;

WindVelocityCodes MakeVelocity(int64 x, int64 y, int64 z) noexcept
{
    return { .X = static_cast<int32>(x), .Y = static_cast<int32>(y), .Z = static_cast<int32>(z) };
}

WindVelocityCodes GetGroundWind(const WeatherChannelCodes& channels) noexcept
{
    return MakeVelocity(channels.Get(WeatherChannel::GroundWindX),
                        channels.Get(WeatherChannel::GroundWindY),
                        channels.Get(WeatherChannel::GroundWindZ));
}

WindVelocityCodes GetCloudWind(const WeatherChannelCodes& channels) noexcept
{
    return MakeVelocity(channels.Get(WeatherChannel::CloudWindX),
                        channels.Get(WeatherChannel::CloudWindY),
                        channels.Get(WeatherChannel::CloudWindZ));
}

WindVelocityCodes
InterpolateMean(const WindProfileRecord& profile, const WeatherChannelCodes& channels, int64 height) noexcept
{
    const WindVelocityCodes ground = GetGroundWind(channels);
    if (height <= profile.GroundHeight)
    {
        return ground;
    }
    const WindVelocityCodes cloud = GetCloudWind(channels);
    const uint64 span = static_cast<uint64>(profile.CloudHeight - profile.GroundHeight);
    const uint64 above = static_cast<uint64>(height - profile.GroundHeight);
    return
    {
        .X = internal::InterpolateCode(ground.X, cloud.X, above, span),
        .Y = internal::InterpolateCode(ground.Y, cloud.Y, above, span),
        .Z = internal::InterpolateCode(ground.Z, cloud.Z, above, span),
    };
}

/// Signed gust pulse in [-PULSE_ONE, PULSE_ONE]: -1 at phase zero, +1 at half a turn, smooth between them.
int64 EvaluateGustPulse(uint64 phase) noexcept
{
    constexpr uint64 HALF_TURN = uint64{1} << (PHASE_BITS - 1);
    // Fold the turn into a triangle in [0, 2^63), then keep the leading PULSE_BITS bits.
    const uint64 triangle = phase < HALF_TURN ? phase : ~phase;
    const int64 t = static_cast<int64>(triangle >> (PHASE_BITS - 1 - PULSE_BITS));
    const int64 smooth = internal::DivideRounded(t * t * (SMOOTHSTEP_QUADRATIC_FACTOR * PULSE_ONE - 2 * t),
                                                 int64{1} << (2 * PULSE_BITS));
    return 2 * smooth - PULSE_ONE;
}

WindVelocityCodes ScaleVelocity(const WindVelocityCodes& velocity, int64 numerator, int64 denominator) noexcept
{
    return MakeVelocity(internal::DivideRounded(velocity.X * numerator, denominator),
                        internal::DivideRounded(velocity.Y * numerator, denominator),
                        internal::DivideRounded(velocity.Z * numerator, denominator));
}

WindVelocityCodes EvaluateGust(const WindProfileRecord& profile,
                               const WindVelocityCodes& mean,
                               uint64 tick,
                               const internal::WindPositionCodes& position) noexcept
{
    if (profile.GustStrength == 0)
    {
        return {};
    }
    // |mean| < 2^18, the strength is at most 2^16 and the pulse at most 2^20, so each product fits int64.
    const int64 scale =
        int64{profile.GustStrength} * EvaluateGustPulse(internal::ComputeGustPhase(profile, tick, position));
    return ScaleVelocity(mean, scale, int64{format::FRACTION_ONE} * PULSE_ONE);
}

/// Velocity of a source at a position, or no contribution on and outside its radius.
bool TryEvaluateSource(const WindSourceRecord& source,
                       const internal::WindPositionCodes& position,
                       WindVelocityCodes& outVelocity) noexcept
{
    const int64 x = position.X - source.CenterX;
    const int64 y = position.Y - source.CenterY;
    const int64 z = position.Z - source.CenterZ;
    const int64 radius = source.Radius;
    // The box test keeps the squared distance below 2^49.
    if (x <= -radius || x >= radius || y <= -radius || y >= radius || z <= -radius || z >= radius)
    {
        return false;
    }
    const uint64 squaredDistance = static_cast<uint64>(x * x + y * y + z * z);
    if (squaredDistance >= static_cast<uint64>(radius * radius))
    {
        return false;
    }
    const int64 depth = radius - internal::ComputeFloorSquareRoot(squaredDistance);
    const int64 weight = internal::ComputeSmoothFraction(depth, source.Falloff);
    WindVelocityCodes velocity = MakeVelocity(source.VelocityX, source.VelocityY, source.VelocityZ);
    if (source.Kind == WindSourceKind::Radial)
    {
        // The squared distance is below 2^47 here, so its scaled square root is exact to 1/256 mm.
        const int64 scaledDistance = internal::ComputeFloorSquareRoot(squaredDistance << (2 * RADIAL_DISTANCE_BITS));
        const int64 scaledSpeed = int64{source.RadialSpeed} * (int64{1} << RADIAL_DISTANCE_BITS);
        // The outward direction is undefined at the centre, so the source contributes nothing there.
        velocity = scaledDistance == 0 ? WindVelocityCodes{}
                                       : MakeVelocity(internal::DivideRounded(scaledSpeed * x, scaledDistance),
                                                      internal::DivideRounded(scaledSpeed * y, scaledDistance),
                                                      internal::DivideRounded(scaledSpeed * z, scaledDistance));
    }
    outVelocity = ScaleVelocity(velocity, weight, format::FRACTION_ONE);
    return true;
}

WindVelocityCodes AddVelocity(const WindVelocityCodes& left, const WindVelocityCodes& right) noexcept
{
    return { .X = left.X + right.X, .Y = left.Y + right.Y, .Z = left.Z + right.Z };
}

/// Scale a velocity toward zero until its speed does not exceed the cap. Returns whether it was faster.
bool ApplySpeedCap(uint32 maximumSpeed, WindVelocityCodes& inoutVelocity) noexcept
{
    const int64 x = inoutVelocity.X;
    const int64 y = inoutVelocity.Y;
    const int64 z = inoutVelocity.Z;
    const uint64 squaredSpeed = static_cast<uint64>(x * x + y * y + z * z);
    const int64 cap = maximumSpeed;
    if (squaredSpeed <= static_cast<uint64>(cap * cap))
    {
        return false;
    }
    // Dividing by the square root rounded up, toward zero, cannot leave a speed above the cap.
    const uint32 root = internal::ComputeFloorSquareRoot(squaredSpeed);
    const int64 speed = uint64{root} * root < squaredSpeed ? int64{root} + 1 : int64{root};
    inoutVelocity = MakeVelocity(x * cap / speed, y * cap / speed, z * cap / speed);
    return true;
}

float32 ConvertLength(int64 codes) noexcept
{
    return static_cast<float32>(static_cast<float64>(codes) / format::LENGTH_CODES_PER_METRE);
}

Vector3 ConvertVelocity(const WindVelocityCodes& velocity) noexcept
{
    return {ConvertLength(velocity.X), ConvertLength(velocity.Y), ConvertLength(velocity.Z)};
}

WindSnapshotLayer MakeLayer(const WeatherChannelCodes& channels) noexcept
{
    WindSnapshotLayer layer;
    layer.GroundWindWorld = ConvertVelocity(GetGroundWind(channels));
    layer.CloudWindWorld = ConvertVelocity(GetCloudWind(channels));
    return layer;
}

void SetLayerBounds(const format::WeatherBoundsWorld& boundsWorld,
                    uint32 featherMillimetres,
                    const internal::WindPositionCodes& origin,
                    WindSnapshotLayer& inoutLayer) noexcept
{
    inoutLayer.MinimumX = ConvertLength(boundsWorld.MinimumX - origin.X);
    inoutLayer.MinimumZ = ConvertLength(boundsWorld.MinimumZ - origin.Z);
    inoutLayer.MaximumX = ConvertLength(boundsWorld.MaximumX - origin.X);
    inoutLayer.MaximumZ = ConvertLength(boundsWorld.MaximumZ - origin.Z);
    inoutLayer.FeatherMetres = ConvertLength(featherMillimetres);
}

/// Smoothstep of a depth over a distance; one when the distance is zero or passed.
float32 ComputeSmoothWeight(float32 depth, float32 distance) noexcept
{
    if (depth >= distance)
    {
        return 1;
    }
    const float32 t = depth / distance;
    return t * t * (static_cast<float32>(SMOOTHSTEP_QUADRATIC_FACTOR) - 2 * t);
}

float32 ComputeLayerCoverage(const WindSnapshotLayer& layer, Vector3 offset) noexcept
{
    if (layer.IsUnbounded == true)
    {
        return layer.Weight;
    }
    const float32 depthX = foundation::math::Min(offset.X - layer.MinimumX, layer.MaximumX - offset.X);
    const float32 depthZ = foundation::math::Min(offset.Z - layer.MinimumZ, layer.MaximumZ - offset.Z);
    const float32 depth = foundation::math::Min(depthX, depthZ);
    return depth <= 0 ? 0 : layer.Weight * ComputeSmoothWeight(depth, layer.FeatherMetres);
}

/// Climate wind of a snapshot at one offset: ground and cloud velocities before height interpolation.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the lower layer, then the upper one, as in the profile.
void ResolveSnapshotLayers(const WindSnapshot& snapshot, Vector3 offset, Vector3& outGround, Vector3& outCloud) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    Vector3 underlyingGround{};
    Vector3 underlyingCloud{};
    float32 remaining = 1;
    for (const WindSnapshotLayer& layer : snapshot.ClimateLayers)
    {
        const float32 weight = ComputeLayerCoverage(layer, offset) * remaining;
        remaining -= weight;
        underlyingGround = underlyingGround + layer.GroundWindWorld * weight;
        underlyingCloud = underlyingCloud + layer.CloudWindWorld * weight;
    }
    Vector3 ground{};
    Vector3 cloud{};
    float32 remainingGround = 1;
    float32 remainingCloud = 1;
    for (const WindSnapshotLayer& layer : snapshot.OverrideLayers)
    {
        const float32 coverage = ComputeLayerCoverage(layer, offset);
        if (layer.HasGroundWind == true)
        {
            const float32 weight = coverage * remainingGround;
            remainingGround -= weight;
            ground = ground + layer.GroundWindWorld * weight;
        }
        if (layer.HasCloudWind == true)
        {
            const float32 weight = coverage * remainingCloud;
            remainingCloud -= weight;
            cloud = cloud + layer.CloudWindWorld * weight;
        }
    }
    outGround = ground + underlyingGround * remainingGround;
    outCloud = cloud + underlyingCloud * remainingCloud;
}

float32 EvaluateSnapshotGust(const WindSnapshot& snapshot, Vector3 offset) noexcept
{
    const float32 phase = snapshot.GustPhaseTurns -
                          (snapshot.GustWaveXTurnsPerMetre * offset.X + snapshot.GustWaveZTurnsPerMetre * offset.Z);
    const float32 turn = phase - static_cast<float32>(foundation::math::Floor(static_cast<float64>(phase)));
    const float32 triangle = 2 * foundation::math::Min(turn, 1 - turn);
    return snapshot.GustStrength * (2 * ComputeSmoothWeight(triangle, 1) - 1);
}

Vector3 EvaluateSnapshotSource(const WindSnapshotSource& source, Vector3 offset) noexcept
{
    const Vector3 fromCenter = offset - source.Center;
    const float32 distance = foundation::math::Length(fromCenter);
    if (distance >= source.RadiusMetres)
    {
        return {};
    }
    const float32 weight = ComputeSmoothWeight(source.RadiusMetres - distance, source.FalloffMetres);
    if (source.Kind == WindSourceKind::Directional)
    {
        return source.VelocityWorld * weight;
    }
    return distance > 0 ? fromCenter * (source.RadialSpeedMetresPerSecond * weight / distance) : Vector3{};
}
} // namespace

namespace internal
{
bool TryQuantizeWindPosition(const Vector3d& positionWorld,
                             const format::WeatherBoundsWorld& boundsWorld,
                             WindPositionCodes& outPosition) noexcept
{
    constexpr int64 LIMIT = format::MAX_DOMAIN_COORDINATE_CODE;
    const float64 scale = format::LENGTH_CODES_PER_METRE;
    WindPositionCodes position;
    if (format::TryQuantizeWeatherCode(positionWorld.X,
                                       scale,
                                       boundsWorld.MinimumX,
                                       boundsWorld.MaximumX,
                                       position.X) == false ||
        format::TryQuantizeWeatherCode(positionWorld.Y, scale, -LIMIT, LIMIT, position.Y) == false ||
        format::TryQuantizeWeatherCode(positionWorld.Z,
                                       scale,
                                       boundsWorld.MinimumZ,
                                       boundsWorld.MaximumZ,
                                       position.Z) == false)
    {
        return false;
    }
    outPosition = position;
    return true;
}

uint32 ComputeFloorSquareRoot(uint64 value) noexcept
{
    // Digit by digit in base two: the bit and the remainder both move down by two bits per step.
    constexpr uint32 HIGHEST_EVEN_BIT = 62;
    uint64 remainder = value;
    uint64 root = 0;
    for (uint64 bit = uint64{1} << HIGHEST_EVEN_BIT; bit != 0; bit >>= 2U)
    {
        if (remainder >= root + bit)
        {
            remainder -= root + bit;
            root = (root >> 1U) + bit;
        }
        else
        {
            root >>= 1U;
        }
    }
    return static_cast<uint32>(root);
}

uint64 ComputeGustPhase(const WindProfileRecord& profile, uint64 tick, const WindPositionCodes& position) noexcept
{
    // Unsigned arithmetic wraps whole turns away, so the phase is exact however late the tick or far the position.
    return profile.GustPhaseStep * tick - static_cast<uint64>(profile.GustWaveX) * static_cast<uint64>(position.X) -
           static_cast<uint64>(profile.GustWaveZ) * static_cast<uint64>(position.Z);
}

WindSample ResolveWind(const Climate& climate,
                       const WeatherChannelCodes& channels,
                       uint64 tick,
                       const WindPositionCodes& position) noexcept
{
    const WindProfileRecord& profile = climate.GetWindProfile();
    WindSample sample;
    sample.Tick = tick;
    sample.Mean = InterpolateMean(profile, channels, position.Y);
    sample.Gust = EvaluateGust(profile, sample.Mean, tick, position);
    for (const WindSourceRecord& source : climate.GetWindSources())
    {
        WindVelocityCodes contribution;
        if (TryEvaluateSource(source, position, contribution) == true)
        {
            sample.Sources = AddVelocity(sample.Sources, contribution);
            ++sample.SourceCount;
        }
    }
    sample.Velocity = AddVelocity(AddVelocity(sample.Mean, sample.Gust), sample.Sources);
    sample.IsCapped = ApplySpeedCap(profile.MaximumSpeed, sample.Velocity);
    return sample;
}

WindSnapshot
CaptureWind(const Climate& climate, const WeatherSimulationState& state, const WindPositionCodes& origin) noexcept
{
    const WindProfileRecord& profile = climate.GetWindProfile();
    const float64 length = format::LENGTH_CODES_PER_METRE;
    WindSnapshot snapshot;
    snapshot.Tick = state.Tick;
    snapshot.OriginWorld = {
        static_cast<float64>(origin.X) / length,
        static_cast<float64>(origin.Y) / length,
        static_cast<float64>(origin.Z) / length,
    };
    for (const format::WeatherRegionRecord& region : climate.GetRegions())
    {
        WindSnapshotLayer layer = MakeLayer(EvaluateSchedule(climate, region.ScheduleIndex, state.Tick));
        SetLayerBounds(region.BoundsWorld, region.FeatherMillimetres, origin, layer);
        LUDUS_REQUIRE(snapshot.ClimateLayers.TryAdd(layer) == true);
    }
    WindSnapshotLayer defaultLayer =
        MakeLayer(EvaluateSchedule(climate, climate.GetHeader().DefaultScheduleIndex, state.Tick));
    defaultLayer.IsUnbounded = true;
    LUDUS_REQUIRE(snapshot.ClimateLayers.TryAdd(defaultLayer) == true);

    foundation::FixedArray<const WeatherOverrideState*, MAX_ACTIVE_WEATHER_OVERRIDES> ordered;
    for (const WeatherOverrideState& active : state.ActiveOverrides)
    {
        LUDUS_REQUIRE(ordered.TryAdd(&active) == true);
    }
    foundation::Sort(ordered.GetData(),
                     ordered.GetSize(),
                     [](const WeatherOverrideState* left, const WeatherOverrideState* right) {
                         return IsOverrideBefore(*left, *right);
                     });
    for (const WeatherOverrideState* active : ordered)
    {
        const auto hasGroup = [active](format::WeatherChannelGroup group) noexcept {
            return (active->ChannelGroups & static_cast<uint32>(group)) != 0;
        };
        WindSnapshotLayer layer = MakeLayer(EvaluateOverrideSource(*active, state.Tick));
        layer.HasGroundWind = hasGroup(format::WeatherChannelGroup::GroundWind);
        layer.HasCloudWind = hasGroup(format::WeatherChannelGroup::CloudWind);
        if (layer.HasGroundWind == false && layer.HasCloudWind == false)
        {
            continue;
        }
        layer.Weight = static_cast<float32>(EvaluateOverrideWeight(*active, state.Tick)) / format::FRACTION_ONE;
        layer.IsUnbounded = active->IsGlobal;
        if (active->IsGlobal == false)
        {
            SetLayerBounds(active->FootprintWorld, active->FootprintFeatherMillimetres, origin, layer);
        }
        LUDUS_REQUIRE(snapshot.OverrideLayers.TryAdd(layer) == true);
    }
    for (const WindSourceRecord& source : climate.GetWindSources())
    {
        const WindSnapshotSource captured
        {
            .Kind = source.Kind,
            .Center =
                {
                    ConvertLength(source.CenterX - origin.X),
                    ConvertLength(source.CenterY - origin.Y),
                    ConvertLength(source.CenterZ - origin.Z),
                },
            .RadiusMetres = ConvertLength(source.Radius),
            .FalloffMetres = ConvertLength(source.Falloff),
            .VelocityWorld = ConvertVelocity(MakeVelocity(source.VelocityX, source.VelocityY, source.VelocityZ)),
            .RadialSpeedMetresPerSecond = ConvertLength(source.RadialSpeed),
        };
        LUDUS_REQUIRE(snapshot.Sources.TryAdd(captured) == true);
    }
    snapshot.GroundHeightMetres = ConvertLength(profile.GroundHeight - origin.Y);
    snapshot.CloudHeightMetres = ConvertLength(profile.CloudHeight - origin.Y);
    snapshot.MaximumSpeedMetresPerSecond = ConvertLength(profile.MaximumSpeed);
    snapshot.GustStrength = static_cast<float32>(profile.GustStrength) / format::FRACTION_ONE;
    // Keep the leading bits a binary32 significand holds, so the phase stays below one turn.
    constexpr uint32 SIGNIFICAND_BITS = 24;
    constexpr float32 TURNS_PER_SIGNIFICAND = 1.0F / static_cast<float32>(uint32{1} << SIGNIFICAND_BITS);
    const uint64 phase = ComputeGustPhase(profile, state.Tick, origin);
    snapshot.GustPhaseTurns = static_cast<float32>(phase >> (PHASE_BITS - SIGNIFICAND_BITS)) * TURNS_PER_SIGNIFICAND;
    constexpr float64 PHASE_TURN = 18446744073709551616.0;
    snapshot.GustWaveXTurnsPerMetre =
        static_cast<float32>(static_cast<float64>(profile.GustWaveX) * length / PHASE_TURN);
    snapshot.GustWaveZTurnsPerMetre =
        static_cast<float32>(static_cast<float64>(profile.GustWaveZ) * length / PHASE_TURN);
    return snapshot;
}
} // namespace internal

Vector3d ConvertWindVelocity(const WindVelocityCodes& velocity) noexcept
{
    const float64 scale = format::LENGTH_CODES_PER_METRE;
    return {
        static_cast<float64>(velocity.X) / scale,
        static_cast<float64>(velocity.Y) / scale,
        static_cast<float64>(velocity.Z) / scale,
    };
}

Vector3 SampleWind(const WindSnapshot& snapshot, Vector3 offsetFromOrigin) noexcept
{
    Vector3 ground;
    Vector3 cloud;
    ResolveSnapshotLayers(snapshot, offsetFromOrigin, ground, cloud);
    const float32 height =
        (offsetFromOrigin.Y - snapshot.GroundHeightMetres) / (snapshot.CloudHeightMetres - snapshot.GroundHeightMetres);
    const Vector3 mean = ground + (cloud - ground) * foundation::math::Clamp(height, 0.0F, 1.0F);
    Vector3 velocity = mean * (1 + EvaluateSnapshotGust(snapshot, offsetFromOrigin));
    for (const WindSnapshotSource& source : snapshot.Sources)
    {
        velocity = velocity + EvaluateSnapshotSource(source, offsetFromOrigin);
    }
    const float32 speed = foundation::math::Length(velocity);
    return speed > snapshot.MaximumSpeedMetresPerSecond ? velocity * (snapshot.MaximumSpeedMetresPerSecond / speed)
                                                        : velocity;
}
} // namespace ludus::gameplay::weather
