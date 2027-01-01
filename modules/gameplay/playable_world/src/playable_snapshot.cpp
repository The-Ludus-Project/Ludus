#include <ludus/gameplay/playable_world/playable_snapshot.h>

#include "internal/manifest_reader.h"

#include <ludus/foundation/base/checked_integer.hpp>

#include <ludus/content/content.h>
#include <ludus/content/scene_format/limits.h>
#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/base/parse_number.hpp>
#include <ludus/foundation/containers/sorted_map.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/strings/utf8.hpp>
#include <ludus/gameplay/playable_world/playable_rain.h>
#include <ludus/graphics/renderer/atmosphere.hpp>

namespace ludus::first_person
{
using namespace ludus::foundation;
using parsing::JsonValue;

namespace
{
bool ReadScalar(JsonValue value, float32& outValue) noexcept
{
    float64 number = 0;
    return value.Number(number) == true && math::TryConvertToFloat32(number, outValue) == true;
}
} // namespace

namespace detail
{
bool MatchesDigest(std::string_view encoded, const content::Digest& digest) noexcept
{
    constexpr std::string_view DIGITS = "0123456789abcdef";
    constexpr uint8 NIBBLE_BITS = 4;
    constexpr uint8 LOW_NIBBLE = 0x0F;
    if (encoded.size() != sizeof(digest.Data) * 2)
    {
        return false;
    }
    for (usize i = 0; i < sizeof(digest.Data); ++i)
    {
        if (encoded[i * 2] != DIGITS[digest.Data[i] >> NIBBLE_BITS] ||
            encoded[i * 2 + 1] != DIGITS[digest.Data[i] & LOW_NIBBLE])
        {
            return false;
        }
    }
    return true;
}

bool ReadAffineFrame(JsonValue value, math::Affine3& outFrame) noexcept
{
    constexpr usize AXES = 3;
    constexpr usize AFFINE_COMPONENTS = AXES * (AXES + 1);
    if (value.Array() == false || value.Count() != AFFINE_COMPONENTS)
    {
        return false;
    }
    math::Affine3 frame;
    for (usize axis = 0; axis < AXES; ++axis)
    {
        const usize start = axis * AXES;
        if (ReadScalar(value.At(start), frame.Columns[axis].X) == false ||
            ReadScalar(value.At(start + 1), frame.Columns[axis].Y) == false ||
            ReadScalar(value.At(start + 2), frame.Columns[axis].Z) == false)
        {
            return false;
        }
    }
    const usize translation = AXES * AXES;
    math::Affine3 inverse;
    if (ReadScalar(value.At(translation), frame.Translation.X) == false ||
        ReadScalar(value.At(translation + 1), frame.Translation.Y) == false ||
        ReadScalar(value.At(translation + 2), frame.Translation.Z) == false ||
        math::TryInverse(frame, inverse) != math::MathStatus::Success)
    {
        return false;
    }
    outFrame = frame;
    return true;
}
} // namespace detail

namespace
{
using detail::MatchesDigest;
using detail::ReadAffineFrame;
namespace format = content::scene_format;

bool ReadHashedBytes(JsonValue value, usize maximumBytes, Array<uint8>& outBytes) noexcept
{
    std::string_view hex;
    std::string_view digest;
    if (value.Fields({"bytes", "sha256"}) == false || value.Get("bytes").String(hex) == false ||
        value.Get("sha256").String(digest) == false || hex.size() % 2 != 0 || hex.size() / 2 > maximumBytes)
    {
        return false;
    }
    constexpr uint8 NIBBLE_BITS = 4;
    constexpr uint8 DECIMAL_DIGITS = 10;
    const auto readNibble = [](char digit, uint8& outNibble) noexcept {
        if (digit >= '0' && digit <= '9')
        {
            outNibble = static_cast<uint8>(digit - '0');
            return true;
        }
        if (digit >= 'a' && digit <= 'f')
        {
            outNibble = static_cast<uint8>(digit - 'a' + DECIMAL_DIGITS);
            return true;
        }
        return false;
    };
    Array<uint8> bytes;
    if (bytes.TryResize(hex.size() / 2) == false)
    {
        return false;
    }
    for (usize i = 0; i < bytes.GetSize(); ++i)
    {
        uint8 high = 0;
        uint8 low = 0;
        if (readNibble(hex[i * 2], high) == false || readNibble(hex[i * 2 + 1], low) == false)
        {
            return false;
        }
        bytes[i] = static_cast<uint8>((high << NIBBLE_BITS) | low);
    }
    if (MatchesDigest(digest, content::Hash(std::span<const uint8>(bytes.GetData(), bytes.GetSize()))) == false)
    {
        return false;
    }
    outBytes = Move(bytes);
    return true;
}

/// Decode the manifest's climate member with the runtime loader that also validates the Editor's cooker output.
bool ReadClimate(JsonValue value, PlayableSnapshot& inoutSnapshot) noexcept
{
    if (value.Null() == true)
    {
        inoutSnapshot.Climate = {};
        return true;
    }
    Array<uint8> bytes;
    gameplay::weather::Climate climate;
    const bool hasRain = value.Get("rain").Valid();
    if ((hasRain == true && value.Fields({"climate", "rain"}) == false) ||
        TryReadPlayableRain(value.Get("rain"), inoutSnapshot.Rain) == false ||
        ReadHashedBytes(hasRain == true ? value.Get("climate") : value,
                        content::weather_format::MAX_CLIMATE_BYTES,
                        bytes) == false ||
        gameplay::weather::TryLoadClimate({bytes.GetData(), bytes.GetSize()}, climate) !=
            content::weather_format::WeatherFormatStatus::Success)
    {
        return false;
    }
    inoutSnapshot.Climate = Move(climate);
    return true;
}

/// Read the weather state Play starts in and check that it restores into the snapshot's climate.
bool ReadWeatherStart(JsonValue value, PlayableSnapshot& inoutSnapshot) noexcept
{
    gameplay::weather::WeatherSimulation simulation;
    return ReadHashedBytes(value, gameplay::weather::MAX_WEATHER_STATE_BYTES, inoutSnapshot.WeatherStart) == true &&
           inoutSnapshot.WeatherStart.IsEmpty() == false &&
           TryMountPlayableWeather(inoutSnapshot, simulation) == gameplay::weather::WeatherSimulationStatus::Success;
}

bool IsDigestText(JsonValue value) noexcept
{
    constexpr std::string_view HEX_DIGITS = "0123456789abcdef";
    std::string_view text;
    return value.String(text) == true && text.size() == sizeof(content::Digest::Data) * 2 &&
           text.find_first_not_of(HEX_DIGITS) == std::string_view::npos;
}

bool ReadAmbience(JsonValue value, bool isSessionScoped, PlayerAmbienceBinding& outBinding) noexcept
{
    float64 gain = 0;
    uint64 fade = 0;
    std::string_view scope;
    const bool hasFields = isSessionScoped == true
                               ? value.Fields({"cue", "revision", "gain", "fadeMilliseconds", "scope"}) == true &&
                                     value.Get("scope").String(scope) == true &&
                                     scope == format::PLAYABLE_AMBIENCE_SESSION
                               : value.Fields({"cue", "revision", "gain", "fadeMilliseconds"});
    if (hasFields == false || value.Get("cue").String(outBinding.Cue) == false ||
        content::ValidId(outBinding.Cue) == false || IsDigestText(value.Get("revision")) == false ||
        value.Get("revision").String(outBinding.Revision) == false || value.Get("gain").Number(gain) == false ||
        gain < 0 || gain > 1 || value.Get("fadeMilliseconds").Integer(fade) == false ||
        fade > format::MAX_AMBIENCE_FADE_MILLISECONDS)
    {
        return false;
    }
    outBinding.IsSessionScoped = isSessionScoped;
    outBinding.Gain = static_cast<float32>(gain);
    outBinding.FadeMilliseconds = static_cast<uint32>(fade);
    return true;
}

bool ReadAmbienceZones(JsonValue value, std::string_view worldCue, PlayerAmbienceZones& outZones) noexcept
{
    content::ambience::AmbienceDiagnostic diagnostic;
    if (value.Fields({"revision", "solarHour", "document"}) == false || IsDigestText(value.Get("revision")) == false ||
        value.Get("revision").String(outZones.Revision) == false ||
        value.Get("solarHour").Number(outZones.StartSolarHour) == false || outZones.StartSolarHour < 0 ||
        outZones.StartSolarHour >= content::ambience::AMBIENCE_HOURS_PER_DAY ||
        content::ambience::TryReadAmbienceZones(value.Get("document"), outZones.Zones, diagnostic) !=
            content::ambience::AmbienceStatus::Success)
    {
        return false;
    }
    for (const content::ambience::AmbienceZone& zone : outZones.Zones.Zones)
    {
        // The World loop and a zone would play the same recording twice.
        if (zone.Cue.Length > 0 && zone.Cue.View() == worldCue)
        {
            return false;
        }
    }
    return true;
}

bool HasValidArtifacts(JsonValue artifacts) noexcept
{
    if (artifacts.Array() == false || artifacts.Count() > format::MAX_CLOSURE_RESOURCES)
    {
        return false;
    }
    // The producer writes the catalog's unique ASCII resource IDs in sorted order.
    std::string_view previous;
    for (usize i = 0; i < artifacts.Count(); ++i)
    {
        const JsonValue record = artifacts.At(i);
        std::string_view id;
        if (record.Get("id").String(id) == false || id <= previous || id.size() > content::MAX_RESOURCE_ID_BYTES ||
            IsDigestText(record.Get("key")) == false)
        {
            return false;
        }
        previous = id;
    }
    return true;
}

bool ReadSourceId(JsonValue value, uint64& outId) noexcept
{
    std::string_view text;
    return value.String(text) == true && ParseUint64(text.data(), text.size(), outId) == NumberParseStatus::Success;
}

bool ReadVector(JsonValue value, math::Vector3& outValue) noexcept
{
    constexpr usize COMPONENTS = 3;
    return value.Count() == COMPONENTS && ReadScalar(value.At(0), outValue.X) == true &&
           ReadScalar(value.At(1), outValue.Y) == true && ReadScalar(value.At(2), outValue.Z) == true;
}

bool ReadEarthSettings(JsonValue observer,
                       const resources::SceneDefinition& scene,
                       PlayerEarthSettings& outEarth) noexcept
{
    using namespace gameplay::world;
    const auto readNumber = [observer](std::string_view field, float64& inoutValue, float64 minimum, float64 maximum) {
        const JsonValue value = observer.Get(field);
        return value.Valid() == false ||
               (value.Number(inoutValue) == true && inoutValue >= minimum && inoutValue <= maximum);
    };
    PlayerEarthSettings candidate;
    bool isEnabled = false;
    const JsonValue lights = observer.Get("cycleLights");
    if (observer.Get(format::PLAYABLE_DAY_NIGHT_ENABLED).Boolean(isEnabled) == false || isEnabled == false ||
        readNumber("celestialTime", candidate.StartingUtcDays, -MAX_EARTH_CELESTIAL_DAYS, MAX_EARTH_CELESTIAL_DAYS) ==
            false ||
        readNumber("celestialLatitude",
                   candidate.LatitudeDegrees,
                   -MAX_EARTH_LATITUDE_DEGREES,
                   MAX_EARTH_LATITUDE_DEGREES) == false ||
        readNumber("celestialLongitude",
                   candidate.LongitudeDegrees,
                   -MAX_EARTH_LONGITUDE_DEGREES,
                   MAX_EARTH_LONGITUDE_DEGREES) == false ||
        readNumber(format::PLAYABLE_DAY_LENGTH,
                   candidate.DayLengthSeconds,
                   format::MIN_PLAYABLE_DAY_SECONDS,
                   format::MAX_PLAYABLE_DAY_SECONDS) == false ||
        ReadSourceId(observer.Get("moonSourceId"), candidate.MoonSourceId) == false || lights.Array() == false ||
        lights.Count() == 0 || lights.Count() > scene.Lights.GetSize())
    {
        return false;
    }
    for (usize index = 0; index < lights.Count(); ++index)
    {
        const JsonValue value = lights.At(index);
        PlayerEarthLight binding;
        bool isSun = false;
        if (value.Fields({"sourceId", "isSun", "manualPhotometry", "illuminance"}) == false ||
            ReadSourceId(value.Get("sourceId"), binding.SourceId) == false || binding.SourceId == 0 ||
            value.Get("isSun").Boolean(isSun) == false ||
            value.Get("manualPhotometry").Boolean(binding.HasManualPhotometry) == false ||
            ReadVector(value.Get("illuminance"), binding.AuthoredIlluminance) == false ||
            binding.AuthoredIlluminance.X < 0 || binding.AuthoredIlluminance.Y < 0 || binding.AuthoredIlluminance.Z < 0)
        {
            return false;
        }
        bool hasLight = false;
        for (const resources::SceneLight& light : scene.Lights)
        {
            if (light.SourceId == binding.SourceId && light.Kind == resources::SceneLightKind::Directional &&
                light.IsEnabled == true)
            {
                hasLight = true;
                break;
            }
        }
        for (const PlayerEarthLight& previous : candidate.Lights)
        {
            if (previous.SourceId == binding.SourceId)
            {
                return false;
            }
        }
        binding.Body = isSun == true ? EarthCelestialBody::Sun : EarthCelestialBody::Moon;
        if (hasLight == false || candidate.Lights.TryAdd(binding) == false)
        {
            return false;
        }
    }
    outEarth = Move(candidate);
    return true;
}

bool ReadBehaviorBinding(JsonValue value, std::string_view entity, PlayerBehaviorBinding& outBinding) noexcept
{
    PlayerBehaviorBinding candidate;
    candidate.Entity = entity;
    const JsonValue door = value.Get(format::PLAYABLE_BEHAVIOR_DOOR);
    const JsonValue flashlight = value.Get("flashlight");
    if (flashlight.Valid() == true &&
        (flashlight.Fields({"player", "pickup", "action", "offsetView", "startsOn"}) == false ||
         flashlight.Get("player").String(candidate.Player) == false || candidate.Player.empty() == true ||
         flashlight.Get("pickup").String(candidate.Pickup) == false ||
         flashlight.Get("action").String(candidate.Action) == false ||
         (candidate.Action != format::PLAYABLE_FLASHLIGHT_ACTION &&
          candidate.Action != format::PLAYABLE_LANTERN_ACTION) ||
         ReadVector(flashlight.Get("offsetView"), candidate.OffsetView) == false ||
         flashlight.Get("startsOn").Boolean(candidate.ShouldStartOn) == false))
    {
        return false;
    }
    const bool hasKnownFields =
        flashlight.Valid() == true ? value.Fields({"asset", "revision", "light", "position", "reach", "flashlight"})
        : door.Valid() == true
            ? value.Fields({"asset", "revision", "light", "position", "reach", format::PLAYABLE_BEHAVIOR_DOOR.data()})
            : value.Fields({"asset", "revision", "light", "position", "reach"});
    if (hasKnownFields == false ||
        (door.Valid() == true && (door.String(candidate.Door) == false || candidate.Door.empty() == true)) ||
        ReadSourceId(value.Get("asset"), candidate.Asset) == false || candidate.Asset == 0 ||
        ReadSourceId(value.Get("revision"), candidate.Revision) == false || candidate.Revision == 0 ||
        ReadSourceId(value.Get("light"), candidate.LightSourceId) == false || candidate.LightSourceId == 0 ||
        ReadVector(value.Get("position"), candidate.PositionWorld) == false ||
        ReadScalar(value.Get("reach"), candidate.ReachMetres) == false ||
        candidate.ReachMetres < format::MIN_PLAYABLE_INTERACT_REACH_METRES ||
        candidate.ReachMetres > format::MAX_PLAYABLE_INTERACT_REACH_METRES)
    {
        return false;
    }
    outBinding = Move(candidate);
    return true;
}

/// Resolve each behavior's door to its placed parts. A door blocks the player, so every part needs a collider, and
/// a sequence cannot also move it.
bool ResolveBehaviorDoors(JsonValue sceneObjects,
                          const SortedMap<usize, bool>& animatedObjects,
                          Array<PlayerBehaviorBinding>& inoutBehaviors) noexcept
{
    for (PlayerBehaviorBinding& binding : inoutBehaviors)
    {
        if (binding.Door.empty() == true)
        {
            continue;
        }
        parsing::JsonArrayReader reader(sceneObjects);
        const usize objectCount = sceneObjects.Count();
        for (usize i = 0; i < objectCount; ++i)
        {
            const JsonValue object = reader.ReadNext();
            std::string_view key;
            bool isCollider = false;
            if (object.Get("entity").String(key) == false || key != binding.Door)
            {
                continue;
            }
            if (object.Get("staticCollider").Boolean(isCollider) == false || isCollider == false ||
                animatedObjects.Contains(i) == true || binding.DoorObjects.TryAdd(i) == false)
            {
                return false;
            }
        }
        if (binding.DoorObjects.IsEmpty() == true)
        {
            return false;
        }
    }
    return true;
}

bool ReadSwitchBinding(JsonValue value, PlayerSwitchBinding& outBinding) noexcept
{
    std::string_view action;
    PlayerSwitchBinding candidate;
    if (value.Fields({"action", "switch", "light", "position", "reach", "startsOff"}) == false ||
        value.Get("action").String(action) == false || action != format::PLAYABLE_TOGGLE_LIGHT ||
        ReadSourceId(value.Get("switch"), candidate.SwitchSourceId) == false || candidate.SwitchSourceId == 0 ||
        ReadSourceId(value.Get("light"), candidate.LightSourceId) == false || candidate.LightSourceId == 0 ||
        ReadVector(value.Get("position"), candidate.PositionWorld) == false ||
        ReadScalar(value.Get("reach"), candidate.ReachMetres) == false ||
        candidate.ReachMetres < format::MIN_PLAYABLE_INTERACT_REACH_METRES ||
        candidate.ReachMetres > format::MAX_PLAYABLE_INTERACT_REACH_METRES ||
        value.Get("startsOff").Boolean(candidate.ShouldStartOff) == false)
    {
        return false;
    }
    outBinding = candidate;
    return true;
}

bool ReadFogBox(JsonValue value, graphics::renderer::FogBox& outBox) noexcept
{
    return ReadVector(value.Get("centerWorld"), outBox.CenterWorld) == true &&
           ReadVector(value.Get("halfSizeWorld"), outBox.HalfSizeWorld) == true;
}

bool ReadFog(JsonValue value, graphics::renderer::FogDescription& outFog) noexcept
{
    outFog = {};
    if (value.Valid() == false)
    {
        return true;
    }
    return value.Get("shouldUseClimate").Boolean(outFog.ShouldUseClimate) == true &&
           ReadScalar(value.Get("heightExtinctionPerMetre"), outFog.HeightExtinctionPerMetre) == true &&
           ReadScalar(value.Get("scaleHeightMetres"), outFog.ScaleHeightMetres) == true &&
           ReadScalar(value.Get("localExtinctionPerMetre"), outFog.LocalExtinctionPerMetre) == true &&
           ReadScalar(value.Get("albedo"), outFog.Albedo) == true &&
           ReadFogBox(value.Get("volume"), outFog.Volume) == true &&
           ReadFogBox(value.Get("shelter"), outFog.Shelter) == true &&
           ReadFogBox(value.Get("blocker"), outFog.Blocker) == true &&
           ReadFogBox(value.Get("secondBlocker"), outFog.SecondBlocker) == true &&
           ReadVector(value.Get("lightPositionWorld"), outFog.LightPositionWorld) == true &&
           ReadVector(value.Get("lightIntensity"), outFog.LightIntensity) == true &&
           ReadScalar(value.Get("lightRangeMetres"), outFog.LightRangeMetres) == true;
}

/// A snapshot written before the climate drove the cloud layer has no "weather" object and keeps it homogeneous.
/// Play integrates the map's displacement from zero, so the snapshot carries none.
bool ReadCloudWeather(JsonValue weather, graphics::renderer::CloudLayerWeather& outWeather) noexcept
{
    if (weather.Valid() == false)
    {
        outWeather = {};
        return true;
    }
    outWeather = {};
    return weather.Get("enabled").Boolean(outWeather.IsEnabled) == true &&
           ReadScalar(weather.Get("coverage"), outWeather.Coverage) == true &&
           ReadScalar(weather.Get("type"), outWeather.Type) == true &&
           ReadScalar(weather.Get("featureMetres"), outWeather.FeatureSizeMetres) == true;
}

/// A snapshot written before the cloud layer existed has no "clouds" object and keeps the layer off.
bool ReadCloudLayer(JsonValue clouds, graphics::renderer::CloudLayerDescription& outClouds) noexcept
{
    if (clouds.Valid() == false)
    {
        outClouds = {};
        return true;
    }
    return clouds.Get("enabled").Boolean(outClouds.IsEnabled) == true &&
           ReadScalar(clouds.Get("baseMetres"), outClouds.BaseHeightMetres) == true &&
           ReadScalar(clouds.Get("thicknessMetres"), outClouds.ThicknessMetres) == true &&
           ReadScalar(clouds.Get("sizeXMetres"), outClouds.SizeXMetres) == true &&
           ReadScalar(clouds.Get("sizeZMetres"), outClouds.SizeZMetres) == true &&
           ReadScalar(clouds.Get("edgeFadeMetres"), outClouds.EdgeFadeMetres) == true &&
           ReadScalar(clouds.Get("density"), outClouds.Density) == true &&
           ReadScalar(clouds.Get("extinctionPerMetre"), outClouds.ExtinctionPerMetre) == true &&
           ReadScalar(clouds.Get("albedo"), outClouds.SingleScatteringAlbedo) == true &&
           ReadScalar(clouds.Get("phaseAsymmetry"), outClouds.PhaseAsymmetry) == true &&
           ReadVector(clouds.Get("axisXWorld"), outClouds.AxisXWorld) == true &&
           ReadCloudWeather(clouds.Get("weather"), outClouds.Weather) == true;
}

bool ReadAuroraLayer(JsonValue aurora, graphics::renderer::AuroraLayerDescription& outAurora) noexcept
{
    if (aurora.Valid() == false)
    {
        outAurora = {};
        return true;
    }
    return aurora.Get("enabled").Boolean(outAurora.IsEnabled) == true &&
           ReadScalar(aurora.Get("emissionPerMetre"), outAurora.EmissionPerMetre) == true &&
           ReadScalar(aurora.Get("timeSeconds"), outAurora.TimeSeconds) == true &&
           ReadVector(aurora.Get("axisXWorld"), outAurora.AxisXWorld) == true;
}

/// The Atmosphere's optional Moon light: absent fields leave the Moon unlinked.
bool ReadAtmosphereMoon(JsonValue sky, graphics::renderer::AtmosphereDescription& outSky) noexcept
{
    const JsonValue sourceId = sky.Get("moonSourceId");
    const JsonValue illuminance = sky.Get("lunarIlluminance");
    if (sourceId.Valid() == false && illuminance.Valid() == false)
    {
        outSky.MoonSourceId = 0;
        outSky.LunarIlluminance = {};
        return true;
    }
    return ReadSourceId(sourceId, outSky.MoonSourceId) == true &&
           ReadVector(illuminance, outSky.LunarIlluminance) == true;
}

bool ReadAtmosphere(JsonValue sky, graphics::renderer::AtmosphereDescription& outSky) noexcept
{
    graphics::renderer::CelestialBackgroundDescription& celestial = outSky.Celestial;
    const JsonValue planets = sky.Get("planets");
    if (planets.Count() != celestial.Planets.GetSize())
    {
        return false;
    }
    for (usize i = 0; i < planets.Count(); ++i)
    {
        if (ReadVector(planets.At(i).Get("directionWorld"), celestial.Planets[i].DirectionWorld) == false ||
            ReadVector(planets.At(i).Get("illuminance"), celestial.Planets[i].Illuminance) == false)
        {
            return false;
        }
    }
    return sky.Get("enabled").Boolean(outSky.IsEnabled) == true &&
           ReadVector(sky.Get("anchorWorld"), outSky.SurfaceAnchorWorld) == true &&
           ReadVector(sky.Get("upWorld"), outSky.SurfaceUpWorld) == true &&
           ReadVector(sky.Get("toSunWorld"), outSky.DirectionToSunWorld) == true &&
           ReadVector(sky.Get("solarIlluminance"), outSky.SolarIlluminance) == true &&
           ReadScalar(sky.Get("solarRadiusRadians"), outSky.SolarAngularRadiusRadians) == true &&
           ReadSourceId(sky.Get("sunSourceId"), outSky.SunSourceId) == true &&
           ReadAtmosphereMoon(sky, outSky) == true && sky.Get("lightScene").Boolean(outSky.ShouldLightScene) == true &&
           sky.Get("celestialEnabled").Boolean(celestial.IsEnabled) == true &&
           ReadScalar(sky.Get("starRadiance"), celestial.StarRadiance) == true &&
           ReadVector(sky.Get("toMoonWorld"), celestial.DirectionToMoonWorld) == true &&
           ReadVector(sky.Get("lunarPeakRadiance"), celestial.LunarPeakRadiance) == true &&
           ReadScalar(sky.Get("lunarRadiusRadians"), celestial.LunarAngularRadiusRadians) == true &&
           ReadScalar(sky.Get("milkyWayRadiance"), celestial.MilkyWayRadiance) == true &&
           ReadVector(sky.Get("galacticNorthWorld"), celestial.GalacticNorthWorld) == true &&
           ReadVector(sky.Get("galacticCenterWorld"), celestial.GalacticCenterWorld) == true &&
           ReadVector(sky.Get("toSunAtMoonWorld"), celestial.DirectionToSunAtMoonWorld) == true &&
           ReadFog(sky.Get("fog"), outSky.Fog) == true && ReadCloudLayer(sky.Get("clouds"), outSky.Clouds) == true &&
           ReadAuroraLayer(sky.Get("aurora"), outSky.Aurora) == true;
}

bool ReadSpawn(JsonValue value, std::string_view key, PlayerSpawn& outSpawn) noexcept
{
    constexpr usize VECTOR_COMPONENTS = 3;
    constexpr usize QUATERNION_COMPONENTS = 4;
    const JsonValue eye = value.Get("eyeWorld");
    const JsonValue rotation = value.Get("orientation");
    PlayerSpawn spawn;
    float64 speed = 0;
    StaticArray<float64, QUATERNION_COMPONENTS> coordinates{};
    if (eye.Count() != VECTOR_COMPONENTS || rotation.Count() != QUATERNION_COMPONENTS ||
        eye.At(0).Number(spawn.Pose.Position.X) == false || eye.At(1).Number(spawn.Pose.Position.Y) == false ||
        eye.At(2).Number(spawn.Pose.Position.Z) == false || math::IsFinite(spawn.Pose.Position) == false ||
        value.Get("speed").Number(speed) == false || math::TryConvertToFloat32(speed, spawn.Speed) == false ||
        spawn.Speed <= 0)
    {
        return false;
    }
    for (usize i = 0; i < QUATERNION_COMPONENTS; ++i)
    {
        if (rotation.At(i).Number(coordinates[i]) == false || math::Abs(coordinates[i]) > 1)
        {
            return false;
        }
    }
    const math::Quaternion orientation{static_cast<float32>(coordinates[0]),
                                       static_cast<float32>(coordinates[1]),
                                       static_cast<float32>(coordinates[2]),
                                       static_cast<float32>(coordinates[QUATERNION_COMPONENTS - 1])};
    if (math::TryNormalize(orientation, spawn.Pose.Orientation) != math::MathStatus::Success)
    {
        return false;
    }
    spawn.Entity = key;
    outSpawn = spawn;
    return true;
}

bool ReadFlickerInteger(JsonValue value, uint32& outNumber) noexcept
{
    uint64 number = 0;
    return value.Integer(number) == true && TryIntegerCast(number, outNumber) == true;
}

bool ReadFlickerVariants(JsonValue values, gameplay::world::LightFlicker& inoutSettings) noexcept
{
    if (values.Array() == false || values.Count() != inoutSettings.Variants.GetSize())
    {
        return false;
    }
    for (usize index = 0; index < values.Count(); ++index)
    {
        const JsonValue value = values.At(index);
        gameplay::world::LightFlickerVariant& variant = inoutSettings.Variants[index];
        if (value.Fields(
                {"weight", "minimumPercent", "fadeDownMilliseconds", "holdMilliseconds", "recoveryMilliseconds"}) ==
                false ||
            ReadFlickerInteger(value.Get("weight"), variant.Weight) == false ||
            ReadFlickerInteger(value.Get("minimumPercent"), variant.MinimumPercent) == false ||
            ReadFlickerInteger(value.Get("fadeDownMilliseconds"), variant.FadeDownMilliseconds) == false ||
            ReadFlickerInteger(value.Get("holdMilliseconds"), variant.HoldMilliseconds) == false ||
            ReadFlickerInteger(value.Get("recoveryMilliseconds"), variant.RecoveryMilliseconds) == false)
        {
            return false;
        }
    }
    inoutSettings.HasWeightedDips = true;
    return true;
}

bool ReadFlickerIntensityDistribution(JsonValue values, gameplay::world::LightFlicker& inoutSettings) noexcept
{
    if (values.Array() == false || values.Count() != inoutSettings.IntensityOutcomes.GetSize())
    {
        return false;
    }
    for (usize index = 0; index < values.Count(); ++index)
    {
        const JsonValue value = values.At(index);
        gameplay::world::LightFlickerIntensityOutcome& outcome = inoutSettings.IntensityOutcomes[index];
        if (value.Fields({"intensityPercent", "chancePercent"}) == false ||
            ReadFlickerInteger(value.Get("intensityPercent"), outcome.IntensityPercent) == false ||
            ReadFlickerInteger(value.Get("chancePercent"), outcome.ChancePercent) == false)
        {
            return false;
        }
    }
    inoutSettings.HasIntensityDistribution = true;
    return true;
}

bool ReadLightFlicker(JsonValue value, uint64 version, gameplay::world::LightFlicker& outSettings) noexcept
{
    gameplay::world::LightFlicker candidate;
    if (value.Object() == false || value.Get("enabled").Boolean(candidate.IsEnabled) == false ||
        ReadFlickerInteger(value.Get("seed"), candidate.Seed) == false)
    {
        return false;
    }
    const JsonValue distribution = value.Get("intensityDistribution");
    if (distribution.Valid() == true)
    {
        if (version < format::PLAYABLE_WORLD_FLICKER_INTENSITY_VERSION ||
            value.Fields({"enabled", "seed", "intensityDistribution"}) == false ||
            ReadFlickerIntensityDistribution(distribution, candidate) == false)
        {
            return false;
        }
    }
    else
    {
        const JsonValue variants = value.Get("variants");
        constexpr usize SINGLE_FIELD_COUNT = 8;
        const usize fieldCount = SINGLE_FIELD_COUNT + (variants.Valid() == true ? 1 : 0);
        if (value.MemberCount() != fieldCount ||
            ReadFlickerInteger(value.Get("minimumPercent"), candidate.MinimumPercent) == false ||
            ReadFlickerInteger(value.Get("dipsPerMinute"), candidate.DipsPerMinute) == false ||
            ReadFlickerInteger(value.Get("fadeDownMilliseconds"), candidate.FadeDownMilliseconds) == false ||
            ReadFlickerInteger(value.Get("holdMilliseconds"), candidate.HoldMilliseconds) == false ||
            ReadFlickerInteger(value.Get("recoveryMilliseconds"), candidate.RecoveryMilliseconds) == false ||
            ReadFlickerInteger(value.Get("irregularityPercent"), candidate.IrregularityPercent) == false ||
            (variants.Valid() == true && (version < format::PLAYABLE_WORLD_WEIGHTED_FLICKER_VERSION ||
                                          ReadFlickerVariants(variants, candidate) == false)))
        {
            return false;
        }
    }
    if (gameplay::world::IsLightFlickerValid(candidate) == false)
    {
        return false;
    }
    outSettings = candidate;
    return true;
}

bool ReadLightFlickerBinding(JsonValue entity, uint64 version, PlayableSnapshot& inoutSnapshot) noexcept
{
    const JsonValue light = entity.Get("light");
    PlayerLightFlicker entry;
    bool isLightEnabled = false;
    bool shouldBake = false;
    const JsonValue bake = light.Get("bakeAlwaysOn");
    if (ReadLightFlicker(light.Get("flicker"), version, entry.Settings) == false ||
        light.Get("enabled").Boolean(isLightEnabled) == false ||
        (bake.Valid() == true && bake.Boolean(shouldBake) == false) ||
        (shouldBake == true && entry.Settings.IsEnabled == true) ||
        ReadSourceId(entity.Get("lightSourceId"), entry.SourceId) == false || entry.SourceId == 0)
    {
        return false;
    }
    if (entry.Settings.IsEnabled == false || isLightEnabled == false)
    {
        return true;
    }
    for (const PlayerLightFlicker& existing : inoutSnapshot.LightFlickers)
    {
        if (existing.SourceId == entry.SourceId)
        {
            return false;
        }
    }
    for (const resources::SceneLight& source : inoutSnapshot.Scene.Lights)
    {
        if (source.SourceId == entry.SourceId && source.IsEnabled == true)
        {
            return inoutSnapshot.LightFlickers.TryAdd(entry);
        }
    }
    return false;
}

bool ReadFluidSurface(JsonValue value, usize objectIndex, PlayableSnapshot& inoutSnapshot, bool hasWaterFormat) noexcept
{
    PlayerFluidSurface surface;
    surface.ObjectIndex = objectIndex;
    const JsonValue water = value.Get(format::PLAYABLE_FLUID_PROCEDURAL_WATER);
    const bool hasValidFields =
        water.Valid() == true
            ? hasWaterFormat == true &&
                  value.Fields({"restingDepth", "initialRipple", "damping", format::PLAYABLE_FLUID_PROCEDURAL_WATER}) ==
                      true &&
                  water.Boolean(surface.ShouldUseProceduralWater) == true
            : value.Fields({"restingDepth", "initialRipple", "damping"});
    return inoutSnapshot.FluidSurfaces.GetSize() < format::MAX_PLAYABLE_FLUID_SURFACES && hasValidFields == true &&
           value.Get("restingDepth").Number(surface.RestingDepth) == true &&
           surface.RestingDepth >= format::MIN_PLAYABLE_FLUID_DEPTH &&
           surface.RestingDepth <= format::MAX_PLAYABLE_FLUID_DEPTH &&
           value.Get("initialRipple").Number(surface.InitialRipple) == true && surface.InitialRipple >= 0 &&
           surface.InitialRipple <= format::MAX_PLAYABLE_FLUID_RIPPLE_METRES &&
           surface.InitialRipple <= surface.RestingDepth * format::MAX_PLAYABLE_FLUID_INITIAL_WAVE &&
           value.Get("damping").Number(surface.Damping) == true && surface.Damping >= 0 &&
           surface.Damping <= format::MAX_PLAYABLE_FLUID_DAMPING && inoutSnapshot.FluidSurfaces.TryAdd(surface) == true;
}

bool ReadSequenceBinding(JsonValue value,
                         JsonValue sceneObjects,
                         std::string_view entity,
                         SortedMap<usize, bool>& inoutAnimatedObjects,
                         PlayerSequenceBinding& outBinding) noexcept
{
    PlayerSequenceBinding binding;
    binding.Entity = entity;
    uint64 target = 0;
    const JsonValue objects = value.Get("objects");
    std::string_view owner;
    if (value.Fields({"clip", "target", "reach", "objects", "pivotToWorld", "worldToRest"}) == false ||
        value.Get("target").Integer(target) == false || target >= sceneObjects.Count() ||
        sceneObjects.At(static_cast<usize>(target)).Get("entity").String(owner) == false || owner != entity ||
        ReadScalar(value.Get("reach"), binding.ReachMetres) == false ||
        binding.ReachMetres < format::MIN_PLAYABLE_INTERACT_REACH_METRES ||
        binding.ReachMetres > format::MAX_PLAYABLE_INTERACT_REACH_METRES ||
        ReadAffineFrame(value.Get("pivotToWorld"), binding.PivotToWorld) == false ||
        ReadAffineFrame(value.Get("worldToRest"), binding.WorldToRest) == false ||
        ReadHashedBytes(value.Get("clip"), format::MAX_PLAYABLE_MANIFEST_BYTES / 2, binding.Clip) == false ||
        binding.Clip.IsEmpty() == true || objects.Array() == false || objects.Count() > sceneObjects.Count() ||
        binding.Objects.TryEnsureCapacity(objects.Count()) == false)
    {
        return false;
    }
    bool hasTarget = false;
    for (usize index = 0; index < objects.Count(); ++index)
    {
        uint64 object = 0;
        if (objects.At(index).Integer(object) == false || object >= sceneObjects.Count() ||
            sceneObjects.At(static_cast<usize>(object)).Get(format::PLAYABLE_FLUID_SURFACE).Valid() == true ||
            inoutAnimatedObjects.TryAddInPlace(static_cast<usize>(object), true).Inserted == false ||
            binding.Objects.TryAdd(static_cast<usize>(object)) == false)
        {
            return false;
        }
        hasTarget = hasTarget == true || object == target;
    }
    if (hasTarget == false)
    {
        return false;
    }
    outBinding = Move(binding);
    return true;
}

bool ValidateFlashlight(const PlayableSnapshot& snapshot) noexcept
{
    const PlayerBehaviorBinding* ruleOrNull = nullptr;
    for (const PlayerBehaviorBinding& binding : snapshot.Behaviors)
    {
        if (binding.Player.empty() == false)
        {
            if (ruleOrNull != nullptr)
            {
                return false;
            }
            ruleOrNull = &binding;
        }
    }
    if (ruleOrNull == nullptr)
    {
        return true;
    }
    const uint64 lightId = ruleOrNull->LightSourceId;
    for (const PlayerBehaviorBinding& binding : snapshot.Behaviors)
    {
        if (&binding != ruleOrNull && binding.LightSourceId == lightId)
        {
            return false;
        }
    }
    for (const PlayerSwitchBinding& binding : snapshot.Switches)
    {
        if (binding.LightSourceId == lightId)
        {
            return false;
        }
    }
    for (const PlayerLightFlicker& binding : snapshot.LightFlickers)
    {
        if (binding.SourceId == lightId)
        {
            return false;
        }
    }
    for (const PlayerSpawn& spawn : snapshot.Spawns)
    {
        if (spawn.Entity == ruleOrNull->Player)
        {
            for (const resources::SceneLight& light : snapshot.Scene.Lights)
            {
                if (light.SourceId == lightId && light.Kind == resources::SceneLightKind::Spot)
                {
                    return true;
                }
            }
        }
    }
    return false;
}

bool ReadBindings(JsonValue root, uint64 version, PlayableSnapshot& inoutSnapshot) noexcept
{
    const bool hasFlickerFormat = version >= format::PLAYABLE_WORLD_LIGHT_FLICKER_VERSION;
    const bool hasWaterFormat = version >= format::PLAYABLE_WORLD_PROCEDURAL_WATER_VERSION;
    const JsonValue entities = root.Get("entities");
    const JsonValue objects = root.Get("objects");
    if (entities.Array() == false || entities.Count() > static_cast<usize>(format::MAX_WORLD_ENTITIES) ||
        objects.Array() == false || objects.Count() != inoutSnapshot.Scene.Objects.GetSize())
    {
        return false;
    }
    SortedMap<std::string_view, bool> entitiesById;
    SortedMap<usize, bool> animatedObjects;
    SortedMap<uint64, bool> switchIdentities;
    SortedMap<uint64, bool> lightIdentities;
    for (usize i = 0; i < entities.Count(); ++i)
    {
        const JsonValue entity = entities.At(i);
        std::string_view key;
        if (entity.Get("id").String(key) == false || key.empty() == true)
        {
            return false;
        }
        if (entitiesById.TryAddInPlace(key, true).Inserted == false)
        {
            return false;
        }
        const JsonValue behavior = entity.Get("interactBehavior");
        if (behavior.Valid() == true)
        {
            PlayerBehaviorBinding binding;
            if (ReadBehaviorBinding(behavior, key, binding) == false ||
                inoutSnapshot.Behaviors.TryAdd(Move(binding)) == false)
            {
                return false;
            }
        }
        const JsonValue switchRule = entity.Get(format::PLAYABLE_ON_INTERACT);
        if (switchRule.Valid() == true)
        {
            PlayerSwitchBinding binding;
            if (version < format::PLAYABLE_WORLD_SWITCH_VERSION || ReadSwitchBinding(switchRule, binding) == false ||
                switchIdentities.TryAddInPlace(binding.SwitchSourceId, true).Inserted == false ||
                inoutSnapshot.Switches.TryAdd(binding) == false)
            {
                return false;
            }
        }
        const JsonValue sequence = entity.Get(format::PLAYABLE_INTERACT_SEQUENCE);
        if (sequence.Valid() == true)
        {
            PlayerSequenceBinding binding;
            if (ReadSequenceBinding(sequence, objects, key, animatedObjects, binding) == false ||
                inoutSnapshot.Sequences.TryAdd(Move(binding)) == false)
            {
                return false;
            }
        }
        if (entity.Get("light").Get("flicker").Valid() == true &&
            (hasFlickerFormat == false || ReadLightFlickerBinding(entity, version, inoutSnapshot) == false))
        {
            return false;
        }
        if (version >= format::PLAYABLE_WORLD_FIXTURE_GLOW_VERSION && entity.Get("light").Valid() == true)
        {
            uint64 sourceId = 0;
            if (ReadSourceId(entity.Get("lightSourceId"), sourceId) == false || sourceId == 0 ||
                lightIdentities.TryAddInPlace(sourceId, true).Inserted == false)
            {
                return false;
            }
        }
        const JsonValue rasterShadows = entity.Get("light").Get("rasterShadows");
        if (rasterShadows.Valid() == true)
        {
            bool shouldCastRasterShadows = true;
            uint64 sourceId = 0;
            if (rasterShadows.Boolean(shouldCastRasterShadows) == false ||
                ReadSourceId(entity.Get("lightSourceId"), sourceId) == false ||
                (shouldCastRasterShadows == false && inoutSnapshot.RasterUnshadowedLightIds.TryAdd(sourceId) == false))
            {
                return false;
            }
        }
        const JsonValue value = entity.Get("spawn");
        if (value.Valid() == true)
        {
            PlayerSpawn spawn;
            if (ReadSpawn(value, key, spawn) == false || inoutSnapshot.Spawns.TryAdd(spawn) == false)
            {
                return false;
            }
        }
    }
    for (usize i = 0; i < objects.Count(); ++i)
    {
        std::string_view key;
        bool isCollider = false;
        uint64 sourceId = 0;
        if (ReadSourceId(objects.At(i).Get("sourceId"), sourceId) == false ||
            sourceId != inoutSnapshot.Scene.Objects[i].SourceId || objects.At(i).Get("entity").String(key) == false ||
            objects.At(i).Get("staticCollider").Boolean(isCollider) == false)
        {
            return false;
        }
        const JsonValue glowLight = objects.At(i).Get(format::PLAYABLE_GLOW_LIGHT);
        if (glowLight.Valid() == true)
        {
            PlayerFixtureGlow glow;
            glow.ObjectIndex = i;
            const uint32 material = inoutSnapshot.Scene.Objects[i].Material;
            // Older readers would ignore the member, so a file that claims their version is not one this cooker wrote.
            if (version < format::PLAYABLE_WORLD_FIXTURE_GLOW_VERSION ||
                ReadSourceId(glowLight, glow.LightSourceId) == false ||
                lightIdentities.Contains(glow.LightSourceId) == false ||
                inoutSnapshot.Scene.Materials[material].IsEmissionDisplayOnly == false ||
                inoutSnapshot.FixtureGlows.TryAdd(glow) == false)
            {
                return false;
            }
        }
        const JsonValue fluidSurface = objects.At(i).Get(format::PLAYABLE_FLUID_SURFACE);
        if (entitiesById.Contains(key) == false ||
            (isCollider == true && inoutSnapshot.ColliderObjects.TryAdd(i) == false) ||
            (fluidSurface.Valid() == true &&
             (version < format::PLAYABLE_WORLD_FLUID_SURFACE_VERSION || isCollider == true ||
              ReadFluidSurface(fluidSurface, i, inoutSnapshot, hasWaterFormat) == false)))
        {
            return false;
        }
    }
    return ValidateFlashlight(inoutSnapshot) == true &&
           ResolveBehaviorDoors(objects, animatedObjects, inoutSnapshot.Behaviors) == true &&
           inoutSnapshot.Spawns.IsEmpty() == false;
}

bool HasBehaviorBinding(JsonValue entities) noexcept
{
    parsing::JsonArrayReader reader(entities);
    for (JsonValue entity = reader.ReadNext(); entity.Valid() == true; entity = reader.ReadNext())
    {
        if (entity.Get(format::PLAYABLE_INTERACT_BEHAVIOR).Valid() == true)
        {
            return true;
        }
    }
    return false;
}
} // namespace
void DecodePlayableSnapshot(BorrowedView<const uint8> bytes,
                            PlayableSnapshot& outSnapshot,
                            PlayableSnapshotDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic = {};
    outDiagnostic.Status = PlayableSnapshotStatus::Unreadable;
    if (bytes.IsValid() == false || bytes.IsEmpty() == true || bytes.GetSize() > MAX_PLAYABLE_SNAPSHOT_BYTES)
    {
        return;
    }
    const std::string_view encoded(reinterpret_cast<const char*>(bytes.GetDataOrNull()), bytes.GetSize());
    const usize end = encoded.substr(0, format::MAX_PLAYABLE_MANIFEST_BYTES + 1).find('\n');
    if (end == std::string_view::npos)
    {
        return;
    }
    PlayableSnapshot candidate;
    parsing::ParseError error;
    parsing::JsonLimits limits;
    limits.MaxInputBytes = format::MAX_PLAYABLE_MANIFEST_BYTES;
    constexpr usize MANIFEST_WORKSPACE_BYTES = usize{128} * 1024 * 1024;
    limits.MaxWorkspaceBytes = MANIFEST_WORKSPACE_BYTES;
    limits.MaxObjectMembers = parsing::MAX_JSON_OBJECT_MEMBERS;
    if (candidate.Manifest.Read(encoded.substr(0, end), error, limits) != parsing::ParseStatus::Ok)
    {
        return;
    }
    const JsonValue root = candidate.Manifest.Root();
    uint64 version = 0;
    if (root.Get("version").Integer(version) == false ||
        (version != format::PLAYABLE_WORLD_VERSION && version != format::PLAYABLE_WORLD_BEHAVIOR_VERSION &&
         version != format::PLAYABLE_WORLD_LIGHT_FLICKER_VERSION &&
         version != format::PLAYABLE_WORLD_WEIGHTED_FLICKER_VERSION &&
         version != format::PLAYABLE_WORLD_FLICKER_INTENSITY_VERSION &&
         version != format::PLAYABLE_WORLD_FLUID_SURFACE_VERSION &&
         version != format::PLAYABLE_WORLD_PROCEDURAL_WATER_VERSION &&
         version != format::PLAYABLE_WORLD_BAKED_LIGHTING_VERSION &&
         version != format::PLAYABLE_WORLD_DAY_NIGHT_VERSION && version != format::PLAYABLE_WORLD_SWITCH_VERSION &&
         version != format::PLAYABLE_WORLD_AMBIENCE_VERSION &&
         version != format::PLAYABLE_WORLD_WEATHER_START_VERSION &&
         version != format::PLAYABLE_WORLD_AMBIENCE_ZONES_VERSION &&
         version != format::PLAYABLE_WORLD_SESSION_AMBIENCE_VERSION &&
         version != format::PLAYABLE_WORLD_VOXEL_VERSION && version != format::PLAYABLE_WORLD_FIXTURE_GLOW_VERSION))
    {
        return;
    }
    const bool hasFlickerFormat = version >= format::PLAYABLE_WORLD_LIGHT_FLICKER_VERSION;
    const JsonValue earthObserver = root.Get("earthObserver");
    const JsonValue dayNightEnabled = earthObserver.Get(format::PLAYABLE_DAY_NIGHT_ENABLED);
    bool isDayNightEnabled = false;
    if (version >= format::PLAYABLE_WORLD_SWITCH_VERSION && dayNightEnabled.Valid() == true &&
        dayNightEnabled.Boolean(isDayNightEnabled) == false)
    {
        return;
    }
    const bool hasDayNightFormat = version == format::PLAYABLE_WORLD_DAY_NIGHT_VERSION || isDayNightEnabled == true;
    const JsonValue sceneBytes = root.Get("sceneBytes");
    // From the ambience version on, every optional member is present and null when the World does not use it.
    const bool hasNullableMembers = version >= format::PLAYABLE_WORLD_AMBIENCE_VERSION;
    const bool hasVoxelMember = version >= format::PLAYABLE_WORLD_VOXEL_VERSION;
    const bool hasVoxels =
        version == format::PLAYABLE_WORLD_VOXEL_VERSION ||
        (version == format::PLAYABLE_WORLD_FIXTURE_GLOW_VERSION && root.Get("voxelGrids").Null() == false);
    const JsonValue ambience = root.Get("ambience");
    const bool isSessionScoped = version == format::PLAYABLE_WORLD_SESSION_AMBIENCE_VERSION ||
                                 (hasVoxelMember == true && ambience.Get("scope").Valid() == true);
    const bool hasZoneMember = version >= format::PLAYABLE_WORLD_AMBIENCE_ZONES_VERSION;
    const bool hasZones = version == format::PLAYABLE_WORLD_AMBIENCE_ZONES_VERSION ||
                          (hasZoneMember == true && root.Get("ambienceZones").Null() == false);
    const JsonValue weatherStart = root.Get("weatherStart");
    const bool hasWeatherStart = version == format::PLAYABLE_WORLD_WEATHER_START_VERSION ||
                                 (hasZoneMember == true && weatherStart.Null() == false);
    const bool hasAmbience = hasNullableMembers == true && (version == format::PLAYABLE_WORLD_AMBIENCE_VERSION ||
                                                            isSessionScoped == true || ambience.Null() == false);
    const bool hasLightingFormat =
        version == format::PLAYABLE_WORLD_BAKED_LIGHTING_VERSION ||
        (hasNullableMembers == true && hasVoxels == false && sceneBytes.Null() == false) ||
        ((version == format::PLAYABLE_WORLD_DAY_NIGHT_VERSION || version == format::PLAYABLE_WORLD_SWITCH_VERSION) &&
         sceneBytes.Valid() == true);
    const JsonValue behaviorPackage = root.Get("behaviorPackage");
    if ((behaviorPackage.Valid() == false || behaviorPackage.Null() == true) &&
        HasBehaviorBinding(root.Get("entities")) == true)
    {
        // Name the absent script package. A door or light that silently ignores E would hide the cause.
        outDiagnostic.Status = PlayableSnapshotStatus::MissingBehaviorPackage;
        return;
    }
    const bool hasBehaviorPackage =
        version == format::PLAYABLE_WORLD_BEHAVIOR_VERSION ||
        (hasFlickerFormat == true && behaviorPackage.Valid() == true &&
         ((hasLightingFormat == false && hasNullableMembers == false) || behaviorPackage.Null() == false));
    const bool hasManifestFields = hasVoxelMember == true       ? root.Fields({"version",
                                                                               "renderer",
                                                                               "world",
                                                                               "source",
                                                                               "worldSha256",
                                                                               "sceneSha256",
                                                                               "entities",
                                                                               "objects",
                                                                               "artifacts",
                                                                               "warnings",
                                                                               "earthObserver",
                                                                               "atmosphere",
                                                                               "climate",
                                                                               "behaviorPackage",
                                                                               "sceneBytes",
                                                                               "ambience",
                                                                               "weatherStart",
                                                                               "ambienceZones",
                                                                               "voxelGrids"})
                                   : hasZoneMember == true      ? root.Fields({"version",
                                                                               "renderer",
                                                                               "world",
                                                                               "source",
                                                                               "worldSha256",
                                                                               "sceneSha256",
                                                                               "entities",
                                                                               "objects",
                                                                               "artifacts",
                                                                               "warnings",
                                                                               "earthObserver",
                                                                               "atmosphere",
                                                                               "climate",
                                                                               "behaviorPackage",
                                                                               "sceneBytes",
                                                                               "ambience",
                                                                               "weatherStart",
                                                                               "ambienceZones"})
                                   : hasWeatherStart == true    ? root.Fields({"version",
                                                                               "renderer",
                                                                               "world",
                                                                               "source",
                                                                               "worldSha256",
                                                                               "sceneSha256",
                                                                               "entities",
                                                                               "objects",
                                                                               "artifacts",
                                                                               "warnings",
                                                                               "earthObserver",
                                                                               "atmosphere",
                                                                               "climate",
                                                                               "behaviorPackage",
                                                                               "sceneBytes",
                                                                               "ambience",
                                                                               "weatherStart"})
                                   : hasNullableMembers == true ? root.Fields({"version",
                                                                               "renderer",
                                                                               "world",
                                                                               "source",
                                                                               "worldSha256",
                                                                               "sceneSha256",
                                                                               "entities",
                                                                               "objects",
                                                                               "artifacts",
                                                                               "warnings",
                                                                               "earthObserver",
                                                                               "atmosphere",
                                                                               "climate",
                                                                               "behaviorPackage",
                                                                               "sceneBytes",
                                                                               "ambience"})
                                   : hasLightingFormat == true
                                       ? root.Fields({"version",
                                                      "renderer",
                                                      "world",
                                                      "source",
                                                      "worldSha256",
                                                      "sceneSha256",
                                                      "entities",
                                                      "objects",
                                                      "artifacts",
                                                      "warnings",
                                                      "earthObserver",
                                                      "atmosphere",
                                                      "climate",
                                                      "behaviorPackage",
                                                      "sceneBytes"})
                                       : (hasBehaviorPackage == true ? root.Fields({"version",
                                                                                    "renderer",
                                                                                    "world",
                                                                                    "source",
                                                                                    "worldSha256",
                                                                                    "sceneSha256",
                                                                                    "entities",
                                                                                    "objects",
                                                                                    "artifacts",
                                                                                    "warnings",
                                                                                    "earthObserver",
                                                                                    "atmosphere",
                                                                                    "climate",
                                                                                    "behaviorPackage"})
                                                                     : root.Fields({"version",
                                                                                    "renderer",
                                                                                    "world",
                                                                                    "source",
                                                                                    "worldSha256",
                                                                                    "sceneSha256",
                                                                                    "entities",
                                                                                    "objects",
                                                                                    "artifacts",
                                                                                    "warnings",
                                                                                    "earthObserver",
                                                                                    "atmosphere",
                                                                                    "climate"}));
    if (hasManifestFields == false ||
        (hasAmbience == true && ReadAmbience(ambience, isSessionScoped, candidate.Ambience) == false) ||
        (hasZones == true &&
         ReadAmbienceZones(root.Get("ambienceZones"), candidate.Ambience.Cue, candidate.AmbienceZones) == false))
    {
        return;
    }
    std::string_view source;
    if (root.Get("source").String(source) == false || source.empty() == true ||
        IsDigestText(root.Get("worldSha256")) == false || HasValidArtifacts(root.Get("artifacts")) == false ||
        root.Get("warnings").Array() == false || root.Get("earthObserver").Object() == false)
    {
        return;
    }
    std::string_view renderer;
    std::string_view world;
    std::string_view digest;
    const usize payloadSize = bytes.GetSize() - end - 1;
    const uint8* payload = bytes.GetDataOrNull() + end + 1;
    uint64 sceneSize = payloadSize;
    if ((hasLightingFormat == true || hasVoxels == true) &&
        (sceneBytes.Integer(sceneSize) == false || sceneSize > payloadSize))
    {
        return;
    }
    const std::span<const uint8> bundle(payload, static_cast<usize>(sceneSize));
    // Separate an unsupported renderer from an unreadable file: once the manifest header is well-formed and names
    // a valid renderer string, a renderer other than raster is a World the player cannot draw, not a corrupt file.
    if (root.Get("renderer").String(renderer) == false)
    {
        return;
    }
    if (renderer != format::PLAYABLE_RASTER_RENDERER)
    {
        outDiagnostic.Status = PlayableSnapshotStatus::UnsupportedRenderer;
        // The renderer came from the parsed manifest, so it is valid UTF-8; keep a bounded copy for the caller,
        // truncating an improbably long name on a code-point boundary rather than dropping it.
        foundation::Utf8View name;
        usize errorOffset = 0;
        if (foundation::ValidateUtf8(renderer, name, errorOffset) == foundation::StringStatus::Ok)
        {
            bool isTruncated = false;
            outDiagnostic.Renderer.AssignTruncatedUtf8(name, isTruncated);
        }
        return;
    }
    if (root.Get("world").String(world) == false || world.empty() == true ||
        root.Get("sceneSha256").String(digest) == false || bundle.size() > format::MAX_ASSEMBLED_BUNDLE_BYTES ||
        MatchesDigest(digest, content::Hash(bundle)) == false ||
        (bundle.empty() == false &&
         resources::SceneDefinition::Decode(bundle.data(), bundle.size(), candidate.Scene) != resources::Status::Ok) ||
        (hasDayNightFormat == true && ReadEarthSettings(earthObserver, candidate.Scene, candidate.Earth) == false) ||
        ReadAtmosphere(root.Get("atmosphere"), candidate.Atmosphere) == false ||
        ReadClimate(root.Get("climate"), candidate) == false ||
        (hasWeatherStart == true && ReadWeatherStart(weatherStart, candidate) == false) ||
        ReadBindings(root, version, candidate) == false)
    {
        return;
    }
    if (hasBehaviorPackage != (candidate.Behaviors.IsEmpty() == false) ||
        (hasBehaviorPackage == true && (ReadHashedBytes(root.Get("behaviorPackage"),
                                                        format::MAX_PLAYABLE_MANIFEST_BYTES / 2,
                                                        candidate.BehaviorPackage) == false ||
                                        candidate.BehaviorPackage.IsEmpty() == true)))
    {
        return;
    }
    const BorrowedView<const uint8> trailing(payload + bundle.size(), payloadSize - bundle.size());
    if (hasVoxels == true && TryReadPlayableVoxels(root.Get("voxelGrids"),
                                                   root.Get("objects"),
                                                   candidate.Scene,
                                                   trailing,
                                                   candidate.VoxelGrids) == false)
    {
        return;
    }
    if (hasLightingFormat == true)
    {
        DecodePlayableLighting(trailing, {bytes.GetDataOrNull(), end}, candidate);
    }
    outDiagnostic.Status = PlayableSnapshotStatus::Ok;
    outSnapshot = Move(candidate);
}

bool DecodePlayableSnapshot(BorrowedView<const uint8> bytes, PlayableSnapshot& outSnapshot) noexcept
{
    PlayableSnapshotDiagnostic diagnostic;
    DecodePlayableSnapshot(bytes, outSnapshot, diagnostic);
    return diagnostic.Status == PlayableSnapshotStatus::Ok;
}

gameplay::weather::WeatherSimulationStatus
TryMountPlayableWeather(const PlayableSnapshot& snapshot, gameplay::weather::WeatherSimulation& outWeather) noexcept
{
    using gameplay::weather::WeatherSimulation;
    using gameplay::weather::WeatherSimulationStatus;
    WeatherSimulation simulation;
    WeatherSimulationStatus status =
        WeatherSimulation::TryMount(snapshot.Climate, format::PLAYABLE_WORLD_TICKS_PER_SECOND, 0, simulation);
    if (status == WeatherSimulationStatus::Success && snapshot.WeatherStart.IsEmpty() == false)
    {
        status = simulation.TryLoadState(snapshot.WeatherStart.AsView());
    }
    if (status == WeatherSimulationStatus::Success)
    {
        outWeather = Move(simulation);
    }
    return status;
}
} // namespace ludus::first_person
