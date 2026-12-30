#include <ludus/graphics/renderer/foliage_wind.hpp>

#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
/// Smoothstep coefficient: 3t^2 - 2t^3.
constexpr float32 SMOOTHSTEP_QUADRATIC_FACTOR = 3.0F;
/// Bit shift packing signed 32-bit cell coordinates into the 64-bit Philox scope.
constexpr uint32 CELL_BITS = sizeof(uint32) * 8;
/// Bit shift packing layer and slot into the 32-bit Philox event.
constexpr uint32 SLOT_BITS = sizeof(uint16) * 8;
/// Engine-owned random dimension separating wind phase from cosmetic density rank (dimension 0).
constexpr uint16 WIND_PHASE_DIMENSION = 1;
/// Subtle coherent sway modulation factor added on top of the root wind velocity.
constexpr float32 SWAY_MODULATION_FRACTION = 0.12F;
/// Sway oscillation frequency in Hz relative to root wind phase.
constexpr float32 SWAY_FREQUENCY_HZ = 0.35F;
/// Spatial wave vector (rad/m) across a plant crown for near-field detail flutter.
constexpr float32 DETAIL_WAVE_X_RADIANS_PER_METRE = 2.32F;
constexpr float32 DETAIL_WAVE_Y_RADIANS_PER_METRE = 3.33F;
constexpr float32 DETAIL_WAVE_Z_RADIANS_PER_METRE = 2.58F;
/// Minimum determinant magnitude before falling back to the rest normal.
constexpr float32 MINIMUM_JACOBIAN_DETERMINANT = 1.0e-6F;
/// Minimum squared normal length before falling back to rest normal.
constexpr float32 MINIMUM_NORMAL_LENGTH = 1.0e-6F;
/// Fixed horizontal perpendicular fallback when wind has zero length.
constexpr float32 DETAIL_DIRECTION_Y = 0.35F;
/// Slope of wind-speed scaling for near-field detail flutter.
constexpr float32 DETAIL_SPEED_SLOPE = 0.1F;

[[nodiscard]] bool AreLayersEqual(const FoliageWindLayer& left, const FoliageWindLayer& right) noexcept
{
    return left == right;
}

[[nodiscard]] bool AreSourcesEqual(const FoliageWindSource& left, const FoliageWindSource& right) noexcept
{
    return left == right;
}

[[nodiscard]] float32 ComputeSmoothWeight(float32 depth, float32 distance) noexcept
{
    if (depth >= distance)
    {
        return 1.0F;
    }
    const float32 t = depth / distance;
    return t * t * (SMOOTHSTEP_QUADRATIC_FACTOR - 2.0F * t);
}

[[nodiscard]] float32 ComputeLayerCoverage(const FoliageWindLayer& layer, math::Vector3 offset) noexcept
{
    if (layer.IsUnbounded == true)
    {
        return layer.Weight;
    }
    const float32 depthX = math::Min(offset.X - layer.MinimumX, layer.MaximumX - offset.X);
    const float32 depthZ = math::Min(offset.Z - layer.MinimumZ, layer.MaximumZ - offset.Z);
    const float32 depth = math::Min(depthX, depthZ);
    return depth <= 0 ? 0.0F : layer.Weight * ComputeSmoothWeight(depth, layer.FeatherMetres);
}

struct WindLayerTotals final
{
    math::Vector3 Ground{};
    math::Vector3 Cloud{};
};

WindLayerTotals ResolveWindLayers(const FoliageWindDescription& wind, math::Vector3 offset) noexcept
{
    math::Vector3 underlyingGround{};
    math::Vector3 underlyingCloud{};
    float32 remaining = 1.0F;
    for (const FoliageWindLayer& layer : wind.ClimateLayers)
    {
        const float32 weight = ComputeLayerCoverage(layer, offset) * remaining;
        remaining -= weight;
        underlyingGround = underlyingGround + layer.GroundWindWorld * weight;
        underlyingCloud = underlyingCloud + layer.CloudWindWorld * weight;
    }
    math::Vector3 ground{};
    math::Vector3 cloud{};
    float32 remainingGround = 1.0F;
    float32 remainingCloud = 1.0F;
    for (const FoliageWindLayer& layer : wind.OverrideLayers)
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
    return
    {
        .Ground = ground + underlyingGround * remainingGround,
        .Cloud = cloud + underlyingCloud * remainingCloud,
    };
}

[[nodiscard]] float32 EvaluateWindGust(const FoliageWindDescription& wind, math::Vector3 offset) noexcept
{
    const float32 phase =
        wind.GustPhaseTurns - (wind.GustWaveXTurnsPerMetre * offset.X + wind.GustWaveZTurnsPerMetre * offset.Z);
    const float32 turn = phase - static_cast<float32>(math::Floor(static_cast<float64>(phase)));
    const float32 triangle = 2.0F * math::Min(turn, 1.0F - turn);
    return wind.GustStrength * (2.0F * ComputeSmoothWeight(triangle, 1.0F) - 1.0F);
}

[[nodiscard]] math::Vector3 EvaluateWindSource(const FoliageWindSource& source, math::Vector3 offset) noexcept
{
    const math::Vector3 fromCenter = offset - source.Center;
    const float32 distance = math::Length(fromCenter);
    if (distance >= source.RadiusMetres)
    {
        return {};
    }
    const float32 weight = ComputeSmoothWeight(source.RadiusMetres - distance, source.FalloffMetres);
    if (source.Kind == FoliageWindSourceKind::Directional)
    {
        return source.VelocityWorld * weight;
    }
    return distance > 0 ? fromCenter * (source.RadialSpeedMetresPerSecond * weight / distance) : math::Vector3{};
}

[[nodiscard]] bool IsValidLayer(const FoliageWindLayer& layer) noexcept
{
    return math::IsFinite(layer.GroundWindWorld) == true && math::IsFinite(layer.CloudWindWorld) == true &&
           math::IsFinite(layer.MinimumX) == true && math::IsFinite(layer.MinimumZ) == true &&
           math::IsFinite(layer.MaximumX) == true && math::IsFinite(layer.MaximumZ) == true &&
           math::IsFinite(layer.FeatherMetres) == true && layer.FeatherMetres >= 0 &&
           math::IsFinite(layer.Weight) == true && layer.Weight >= 0 && layer.Weight <= 1;
}

[[nodiscard]] bool IsValidSource(const FoliageWindSource& source) noexcept
{
    return math::IsFinite(source.Center) == true && math::IsFinite(source.RadiusMetres) == true &&
           source.RadiusMetres > 0 && math::IsFinite(source.FalloffMetres) == true && source.FalloffMetres >= 0 &&
           math::IsFinite(source.VelocityWorld) == true && math::IsFinite(source.RadialSpeedMetresPerSecond) == true;
}

[[nodiscard]] math::Vector3 SafeNormalize(const math::Vector3& vector, const math::Vector3& fallback) noexcept
{
    const float32 length = math::Length(vector);
    return length > MINIMUM_NORMAL_LENGTH && math::IsFinite(length) == true ? vector * (1.0F / length) : fallback;
}
} // namespace

bool operator==(const FoliageWindDescription& left, const FoliageWindDescription& right) noexcept
{
    if (left.Mode != right.Mode || left.Tick != right.Tick || left.TimeSeconds != right.TimeSeconds ||
        left.OriginWorld != right.OriginWorld || left.GroundHeightMetres != right.GroundHeightMetres ||
        left.CloudHeightMetres != right.CloudHeightMetres ||
        left.MaximumSpeedMetresPerSecond != right.MaximumSpeedMetresPerSecond ||
        left.GustStrength != right.GustStrength || left.GustPhaseTurns != right.GustPhaseTurns ||
        left.GustWaveXTurnsPerMetre != right.GustWaveXTurnsPerMetre ||
        left.GustWaveZTurnsPerMetre != right.GustWaveZTurnsPerMetre ||
        left.IsDetailBendEnabled != right.IsDetailBendEnabled ||
        left.ClimateLayers.GetSize() != right.ClimateLayers.GetSize() ||
        left.OverrideLayers.GetSize() != right.OverrideLayers.GetSize() ||
        left.Sources.GetSize() != right.Sources.GetSize())
    {
        return false;
    }
    for (usize i = 0; i < left.ClimateLayers.GetSize(); ++i)
    {
        if (AreLayersEqual(left.ClimateLayers[i], right.ClimateLayers[i]) == false)
        {
            return false;
        }
    }
    for (usize i = 0; i < left.OverrideLayers.GetSize(); ++i)
    {
        if (AreLayersEqual(left.OverrideLayers[i], right.OverrideLayers[i]) == false)
        {
            return false;
        }
    }
    for (usize i = 0; i < left.Sources.GetSize(); ++i)
    {
        if (AreSourcesEqual(left.Sources[i], right.Sources[i]) == false)
        {
            return false;
        }
    }
    return true;
}

bool IsValidFoliageWindProfile(const FoliageWindProfile& profile) noexcept
{
    return math::IsFinite(profile.ReferenceHeightMetres) == true && profile.ReferenceHeightMetres > 0 &&
           math::IsFinite(profile.MainBendMetresPerMetrePerSecond) == true &&
           profile.MainBendMetresPerMetrePerSecond >= 0 && math::IsFinite(profile.MaximumMainBendMetres) == true &&
           profile.MaximumMainBendMetres >= 0 && math::IsFinite(profile.DetailBendAmplitudeMetres) == true &&
           profile.DetailBendAmplitudeMetres >= 0 && math::IsFinite(profile.DetailBendFrequencyHz) == true &&
           profile.DetailBendFrequencyHz >= 0 && math::IsFinite(profile.MaximumDetailBendMetres) == true &&
           profile.MaximumDetailBendMetres >= 0 && math::IsFinite(profile.DetailFadeStartMetres) == true &&
           profile.DetailFadeStartMetres >= 0 && math::IsFinite(profile.DetailFadeEndMetres) == true &&
           profile.DetailFadeEndMetres >= 0 &&
           (profile.DetailFadeEndMetres == 0 || profile.DetailFadeEndMetres >= profile.DetailFadeStartMetres);
}

bool IsValidFoliageWind(const FoliageWindDescription& wind) noexcept
{
    if (wind.Mode != FoliageWindMode::Active)
    {
        return wind.Mode == FoliageWindMode::Calm || wind.Mode == FoliageWindMode::CalmFallback;
    }
    if (math::IsFinite(wind.TimeSeconds) == false || math::IsFinite(wind.OriginWorld) == false ||
        math::IsFinite(wind.GroundHeightMetres) == false || math::IsFinite(wind.CloudHeightMetres) == false ||
        wind.CloudHeightMetres <= wind.GroundHeightMetres ||
        math::IsFinite(wind.MaximumSpeedMetresPerSecond) == false || wind.MaximumSpeedMetresPerSecond < 0 ||
        math::IsFinite(wind.GustStrength) == false || wind.GustStrength < 0 || wind.GustStrength > 1 ||
        math::IsFinite(wind.GustPhaseTurns) == false || math::IsFinite(wind.GustWaveXTurnsPerMetre) == false ||
        math::IsFinite(wind.GustWaveZTurnsPerMetre) == false)
    {
        return false;
    }
    for (const FoliageWindLayer& layer : wind.ClimateLayers)
    {
        if (IsValidLayer(layer) == false)
        {
            return false;
        }
    }
    for (const FoliageWindLayer& layer : wind.OverrideLayers)
    {
        if (IsValidLayer(layer) == false)
        {
            return false;
        }
    }
    for (const FoliageWindSource& source : wind.Sources)
    {
        if (IsValidSource(source) == false)
        {
            return false;
        }
    }
    return true;
}

bool IsFoliageWindActive(const FoliageWindDescription& wind) noexcept
{
    return wind.Mode == FoliageWindMode::Active && IsValidFoliageWind(wind) == true &&
           wind.MaximumSpeedMetresPerSecond > 0;
}

math::Vector3 SampleFoliageWind(const FoliageWindDescription& wind, math::Vector3 offsetFromOrigin) noexcept
{
    if (wind.Mode != FoliageWindMode::Active || wind.MaximumSpeedMetresPerSecond <= 0 ||
        wind.CloudHeightMetres <= wind.GroundHeightMetres)
    {
        return {};
    }
    const WindLayerTotals layers = ResolveWindLayers(wind, offsetFromOrigin);
    const math::Vector3 ground = layers.Ground;
    const math::Vector3 cloud = layers.Cloud;
    const float32 height =
        (offsetFromOrigin.Y - wind.GroundHeightMetres) / (wind.CloudHeightMetres - wind.GroundHeightMetres);
    const math::Vector3 mean = ground + (cloud - ground) * math::Clamp(height, 0.0F, 1.0F);
    math::Vector3 velocity = mean * (1.0F + EvaluateWindGust(wind, offsetFromOrigin));
    for (const FoliageWindSource& source : wind.Sources)
    {
        velocity = velocity + EvaluateWindSource(source, offsetFromOrigin);
    }
    const float32 speed = math::Length(velocity);
    return speed > wind.MaximumSpeedMetresPerSecond ? velocity * (wind.MaximumSpeedMetresPerSecond / speed) : velocity;
}

float32 ComputeFoliagePlacementPhaseRadians(const FoliageKey& key) noexcept
{
    const uint64 scope = (uint64{static_cast<uint32>(key.CellZ)} << CELL_BITS) | static_cast<uint32>(key.CellX);
    const uint32 event = (uint32{key.Layer} << SLOT_BITS) | key.Slot;
    return math::SampleFloat01({key.Domain}, {scope, event, WIND_PHASE_DIMENSION}) * math::kTauF;
}

float32 ComputeFoliageDetailFade(float32 distanceMetres, const FoliageWindProfile& profile) noexcept
{
    if (profile.DetailFadeEndMetres <= 0 || profile.DetailFadeEndMetres <= profile.DetailFadeStartMetres)
    {
        return 1.0F;
    }
    if (distanceMetres <= profile.DetailFadeStartMetres)
    {
        return 1.0F;
    }
    if (distanceMetres >= profile.DetailFadeEndMetres)
    {
        return 0.0F;
    }
    const float32 t = (distanceMetres - profile.DetailFadeStartMetres) /
                      (profile.DetailFadeEndMetres - profile.DetailFadeStartMetres);
    return 1.0F - t * t * (SMOOTHSTEP_QUADRATIC_FACTOR - 2.0F * t);
}

float32 ComputeFoliageWindBoundsMargin(const FoliageWindProfile& profile, const FoliageWindDescription& wind) noexcept
{
    if (profile.IsAnchored == true || IsFoliageWindActive(wind) == false || IsValidFoliageWindProfile(profile) == false)
    {
        return 0.0F;
    }
    const float32 detailMargin = wind.IsDetailBendEnabled == true && profile.DetailBendAmplitudeMetres > 0
                                     ? profile.MaximumDetailBendMetres
                                     : 0.0F;
    return profile.MaximumMainBendMetres + detailMargin;
}

FoliageWindInstance ComputeFoliageInstanceWind(const FoliageWindDescription& wind,
                                               const FoliageWindProfile& profile,
                                               const math::Affine3& rootTransform,
                                               const FoliageKey& key,
                                               float32 detailFade) noexcept
{
    FoliageWindInstance result{};
    if (profile.IsAnchored == true || IsFoliageWindActive(wind) == false || IsValidFoliageWindProfile(profile) == false)
    {
        return result;
    }
    const math::Vector3 offsetFromOrigin{
        static_cast<float32>(static_cast<float64>(rootTransform.Translation.X) - wind.OriginWorld.X),
        static_cast<float32>(static_cast<float64>(rootTransform.Translation.Y) - wind.OriginWorld.Y),
        static_cast<float32>(static_cast<float64>(rootTransform.Translation.Z) - wind.OriginWorld.Z)};
    const math::Vector3 windWorld = SampleFoliageWind(wind, offsetFromOrigin);
    const float32 speedWorld = math::Length(windWorld);
    if (speedWorld <= 0 || math::IsFinite(speedWorld) == false)
    {
        return result;
    }
    // Project World wind into mesh-local horizontal axes without distorting by plant uniform scale.
    const math::Vector3 axisX = SafeNormalize(rootTransform.Columns[0], {1.0F, 0.0F, 0.0F});
    const math::Vector3 axisZ = SafeNormalize(rootTransform.Columns[2], {0.0F, 0.0F, 1.0F});
    const float32 localX = math::Dot(windWorld, axisX);
    const float32 localZ = math::Dot(windWorld, axisZ);
    const float32 localHorizontalSpeed = math::Sqrt(localX * localX + localZ * localZ);

    const float32 instancePhase = ComputeFoliagePlacementPhaseRadians(key);
    const float32 swayAngle = (wind.TimeSeconds * SWAY_FREQUENCY_HZ * math::kTauF) + instancePhase;
    const float32 swayFactor = 1.0F + SWAY_MODULATION_FRACTION * math::Sin(swayAngle);

    const float32 referenceHeight = profile.ReferenceHeightMetres;
    const float32 rawBendMetres =
        localHorizontalSpeed * profile.MainBendMetresPerMetrePerSecond * math::Max(swayFactor, 0.0F);
    const float32 clampedBendMetres =
        profile.MaximumMainBendMetres > 0 ? math::Min(rawBendMetres, profile.MaximumMainBendMetres) : 0.0F;
    float32 bendX = 0.0F;
    float32 bendZ = 0.0F;
    if (localHorizontalSpeed > MINIMUM_NORMAL_LENGTH && clampedBendMetres > 0)
    {
        const float32 inverseSpeed = 1.0F / localHorizontalSpeed;
        const float32 inverseHeightSquared = 1.0F / (referenceHeight * referenceHeight);
        bendX = localX * inverseSpeed * clampedBendMetres * inverseHeightSquared;
        bendZ = localZ * inverseSpeed * clampedBendMetres * inverseHeightSquared;
    }

    float32 detailAmplitude = 0.0F;
    math::Vector3 detailDirection{};
    float32 detailPhase = 0.0F;
    if (wind.IsDetailBendEnabled == true && profile.DetailBendAmplitudeMetres > 0 &&
        profile.MaximumDetailBendMetres > 0 && detailFade > 0)
    {
        const float32 clampedFade = math::Clamp(detailFade, 0.0F, 1.0F);
        detailAmplitude = math::Min(profile.DetailBendAmplitudeMetres * clampedFade *
                                        math::Min(speedWorld, 1.0F + speedWorld * DETAIL_SPEED_SLOPE),
                                    profile.MaximumDetailBendMetres * clampedFade);
        if (localHorizontalSpeed > MINIMUM_NORMAL_LENGTH)
        {
            const float32 inverseSpeed = 1.0F / localHorizontalSpeed;
            detailDirection =
                SafeNormalize({-localZ * inverseSpeed, DETAIL_DIRECTION_Y, localX * inverseSpeed}, {1.0F, 0.0F, 0.0F});
        }
        else
        {
            detailDirection = {1.0F, 0.0F, 0.0F};
        }
        detailPhase = (wind.TimeSeconds * profile.DetailBendFrequencyHz * math::kTauF) + instancePhase;
    }

    result.BendAndHeight = {bendX, bendZ, referenceHeight, detailAmplitude};
    result.DetailDirectionAndPhase = {detailDirection.X, detailDirection.Y, detailDirection.Z, detailPhase};
    result.DetailWaveAndLimit = {DETAIL_WAVE_X_RADIANS_PER_METRE,
                                 DETAIL_WAVE_Y_RADIANS_PER_METRE,
                                 DETAIL_WAVE_Z_RADIANS_PER_METRE,
                                 ComputeFoliageWindBoundsMargin(profile, wind)};
    return result;
}

void EvaluateFoliageWindVertex(const FoliageWindInstance& instance,
                               const math::Vector3& positionMesh,
                               const math::Vector3& normalMesh,
                               const math::Vector4& tangentMesh,
                               FoliageWindVertex& outVertex) noexcept
{
    const float32 bendX = instance.BendAndHeight.X;
    const float32 bendZ = instance.BendAndHeight.Y;
    const float32 referenceHeight = instance.BendAndHeight.Z;
    const float32 detailAmplitude = instance.BendAndHeight.W;
    const bool hasMainBend = bendX != 0 || bendZ != 0;
    const bool hasDetailBend = detailAmplitude > 0;
    if ((hasMainBend == false && hasDetailBend == false) || referenceHeight <= 0 || positionMesh.Y <= 0)
    {
        outVertex =
        {
            .PositionMesh = positionMesh,
            .NormalMesh = normalMesh,
            .TangentMesh = tangentMesh,
        };
        return;
    }

    // Main bend: quadratic on [0, referenceHeight], strictly zero at and below y = 0, flat-clamped above.
    const float32 clampedHeight = math::Min(positionMesh.Y, referenceHeight);
    const float32 heightSquared = clampedHeight * clampedHeight;
    const float32 mainSlopeX = positionMesh.Y <= referenceHeight ? 2.0F * bendX * positionMesh.Y : 0.0F;
    const float32 mainSlopeZ = positionMesh.Y <= referenceHeight ? 2.0F * bendZ * positionMesh.Y : 0.0F;
    const float32 mainDisplacementX = bendX * heightSquared;
    const float32 mainDisplacementZ = bendZ * heightSquared;
    math::Vector3 displacement{mainDisplacementX, 0.0F, mainDisplacementZ};

    // Deformation Jacobian J = I + d(displacement) / d(positionMesh), stored by columns.
    math::Vector3 column0{1.0F, 0.0F, 0.0F};
    math::Vector3 column1{mainSlopeX, 1.0F, mainSlopeZ};
    math::Vector3 column2{0.0F, 0.0F, 1.0F};

    if (hasDetailBend == true)
    {
        const math::Vector3 detailDirection{instance.DetailDirectionAndPhase.X,
                                            instance.DetailDirectionAndPhase.Y,
                                            instance.DetailDirectionAndPhase.Z};
        const math::Vector3 wave{instance.DetailWaveAndLimit.X,
                                 instance.DetailWaveAndLimit.Y,
                                 instance.DetailWaveAndLimit.Z};
        const float32 normalizedHeight = clampedHeight / referenceHeight;
        const float32 detailWeightSlopeY = positionMesh.Y <= referenceHeight ? 1.0F / referenceHeight : 0.0F;
        const float32 phase = instance.DetailDirectionAndPhase.W + math::Dot(wave, positionMesh);
        const float32 sine = math::Sin(phase);
        const float32 cosine = math::Cos(phase);
        const float32 amplitudeWeight = detailAmplitude * normalizedHeight;
        displacement = displacement + detailDirection * (amplitudeWeight * sine);

        const float32 dScalarDx = detailAmplitude * normalizedHeight * cosine * wave.X;
        const float32 dScalarDy = detailAmplitude * (detailWeightSlopeY * sine + normalizedHeight * cosine * wave.Y);
        const float32 dScalarDz = detailAmplitude * normalizedHeight * cosine * wave.Z;
        column0 = column0 + detailDirection * dScalarDx;
        column1 = column1 + detailDirection * dScalarDy;
        column2 = column2 + detailDirection * dScalarDz;
    }

    const float32 maxLimit = instance.DetailWaveAndLimit.W;
    if (maxLimit > 0)
    {
        const float32 displacementLength = math::Length(displacement);
        if (displacementLength > maxLimit)
        {
            displacement = displacement * (maxLimit / displacementLength);
        }
    }

    outVertex.PositionMesh = positionMesh + displacement;

    // Exact cofactor (inverse-transpose) normal transform; preserves unit length and matches centered finite
    // differences.
    const math::Vector3 cofactor0 = math::Cross(column1, column2);
    const math::Vector3 cofactor1 = math::Cross(column2, column0);
    const math::Vector3 cofactor2 = math::Cross(column0, column1);
    const float32 determinant = math::Dot(column0, cofactor0);
    if (math::Abs(determinant) > MINIMUM_JACOBIAN_DETERMINANT && math::IsFinite(determinant) == true)
    {
        const float32 orientation = determinant < 0 ? -1.0F : 1.0F;
        const math::Vector3 transformedNormal =
            (cofactor0 * normalMesh.X + cofactor1 * normalMesh.Y + cofactor2 * normalMesh.Z) * orientation;
        outVertex.NormalMesh = SafeNormalize(transformedNormal, normalMesh);
        const math::Vector3 transformedTangent =
            column0 * tangentMesh.X + column1 * tangentMesh.Y + column2 * tangentMesh.Z;
        const math::Vector3 unitTangent =
            SafeNormalize(transformedTangent, {tangentMesh.X, tangentMesh.Y, tangentMesh.Z});
        outVertex.TangentMesh = {unitTangent.X, unitTangent.Y, unitTangent.Z, tangentMesh.W * orientation};
    }
    else
    {
        outVertex.NormalMesh = normalMesh;
        outVertex.TangentMesh = tangentMesh;
    }
}
} // namespace ludus::graphics::renderer
