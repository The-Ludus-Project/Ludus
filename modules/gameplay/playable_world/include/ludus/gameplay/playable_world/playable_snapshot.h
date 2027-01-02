#pragma once

// Decoded cooked first-person playable World (.luplay). The format and its preparation are owned by
// docs/architecture/playable-world-workflow.md#prepare-a-first-person-world-snapshot. The namespace names the
// first-person route whose players consume this content.

#include <ludus/foundation/base/types.h>

#include <ludus/content/ambience/ambience_zones.h>
#include <ludus/content/scene_format/cooked_world_lighting.h>
#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/gameplay/camera/camera.hpp>
#include <ludus/gameplay/playable_world/playable_lighting.h>
#include <ludus/gameplay/playable_world/playable_rain.h>
#include <ludus/gameplay/playable_world/playable_voxel.h>
#include <ludus/gameplay/weather/climate.h>
#include <ludus/gameplay/weather/weather_simulation.h>
#include <ludus/gameplay/world/celestial_transform.hpp>
#include <ludus/gameplay/world/light_flicker.h>
#include <ludus/graphics/renderer/atmosphere.hpp>
#include <ludus/runtime/resources/scene.h>

#include <string_view>

namespace ludus::first_person
{
/// Encoded admission bound including the manifest terminator and the scene payload.
inline constexpr foundation::usize MAX_PLAYABLE_SNAPSHOT_BYTES =
    content::scene_format::MAX_PLAYABLE_MANIFEST_BYTES + 1 + content::scene_format::MAX_ASSEMBLED_BUNDLE_BYTES +
    content::scene_format::MAX_COOKED_WORLD_LIGHTING_BYTES + content::scene_format::MAX_PLAYABLE_VOXEL_BYTES;

/// Spawn identity borrows the snapshot's manifest. Position is the eye in metres.
struct PlayerSpawn final
{
    std::string_view Entity;           ///< Authored spawn entity identifier, borrowed from the manifest.
    gameplay::camera::CameraPose Pose; ///< Starting eye pose in World space.
    foundation::float32 Speed = 0;     ///< Walking speed in metres per second.
};

/// One cooked interaction, addressed by the authored entity, package entrypoint, and resolved light identity.
struct PlayerBehaviorBinding final
{
    std::string_view Entity;                 ///< Authored entity identifier, borrowed from the manifest.
    foundation::math::Vector3 PositionWorld; ///< Interaction point in World space, in metres.
    foundation::float32 ReachMetres = 0;     ///< Largest eye distance that can interact, in metres.
    foundation::uint64 LightSourceId = 0;    ///< Stable source identifier of the light the behavior controls.
    foundation::uint64 Asset = 0;            ///< Behavior package asset identity.
    foundation::uint64 Revision = 0;         ///< Behavior package revision.
    std::string_view Door; ///< Entity the behavior may open, borrowed from the manifest. Empty without a door.
    /// Door parts as indices into the decoded scene's objects. Each one has a static collider.
    foundation::Array<foundation::usize> DoorObjects;
    /// First Person Player key for a flashlight. Empty for a proximity script. Borrows the manifest.
    std::string_view Player;
    /// Prop key borrowed from the manifest. Empty in a carry-in World.
    std::string_view Pickup;
    /// Named flashlight action borrowed from the manifest.
    std::string_view Action;
    /// Mount displacement from the eye in camera-local metres, including the attachment offset.
    foundation::math::Vector3 OffsetView{};
    /// Initial switch state on acquisition. A carried item retains its session state.
    bool ShouldStartOn = false;
};

/// One typed On Interact rule, with both identities resolved by preparation.
struct PlayerSwitchBinding final
{
    foundation::uint64 SwitchSourceId = 0;   ///< Stable source identifier of the switch object.
    foundation::uint64 LightSourceId = 0;    ///< Stable source identifier of the light it toggles.
    foundation::math::Vector3 PositionWorld; ///< Interaction point in World space, in metres.
    foundation::float32 ReachMetres = 0;     ///< Largest eye distance that can interact, in metres.
    bool ShouldStartOff = false;             ///< Whether the light starts switched off.
};

/// A cooked Interact Sequence and the object assembly resolved by World preparation.
struct PlayerSequenceBinding final
{
    std::string_view Entity;                      ///< Authored entity identifier, borrowed from the manifest.
    foundation::float32 ReachMetres = 0;          ///< Largest eye distance that can interact, in metres.
    foundation::math::Affine3 PivotToWorld;       ///< Sequence pivot frame in World space.
    foundation::math::Affine3 WorldToRest;        ///< Inverse of the assembly's rest pose.
    foundation::Array<foundation::usize> Objects; ///< Indices into the decoded scene's objects.
    foundation::Array<foundation::uint8> Clip;    ///< Cooked sequence clip bytes.
};

/// Enabled flicker for an enabled authored light, addressed by the cooked scene's stable source ID.
struct PlayerLightFlicker final
{
    foundation::uint64 SourceId = 0;        ///< Stable source identifier of the flickering light.
    gameplay::world::LightFlicker Settings; ///< Authored flicker settings.
};

/// A Display-only lamp whose glow follows one authored light. At most one record names each object.
struct PlayerFixtureGlow final
{
    foundation::usize ObjectIndex = 0;    ///< Index into the decoded scene's objects.
    foundation::uint64 LightSourceId = 0; ///< Stable source identifier. The scene omits a light authored as disabled.
};

/// Fluid settings applied to one object in the decoded scene.
struct PlayerFluidSurface final
{
    foundation::usize ObjectIndex = 0;     ///< Index into the decoded scene's objects.
    foundation::float64 RestingDepth = 0;  ///< Still-water depth in metres.
    foundation::float64 InitialRipple = 0; ///< Starting ripple height in metres.
    foundation::float64 Damping = 0;       ///< Wave damping per second.
    bool ShouldUseProceduralWater = false; ///< Whether Raster draws the surface with procedural water.
};

/// Authored Earth light data survives cooking even when the light starts below the horizon.
struct PlayerEarthLight final
{
    foundation::uint64 SourceId = 0; ///< Stable source identifier of the light.
    /// The celestial body whose position drives the light.
    gameplay::world::EarthCelestialBody Body = gameplay::world::EarthCelestialBody::Sun;
    foundation::math::Vector3 AuthoredIlluminance{}; ///< Authored RGB illuminance in lux.
    bool HasManualPhotometry = false;                ///< Whether the author set the illuminance explicitly.
};

/// The Earth observer and day/night cycle the World authors. Lights is empty without one.
struct PlayerEarthSettings final
{
    foundation::float64 StartingUtcDays = 0;  ///< Play's starting instant in UTC days.
    foundation::float64 LatitudeDegrees = 0;  ///< Observer latitude in degrees.
    foundation::float64 LongitudeDegrees = 0; ///< Observer longitude in degrees.
    /// Real seconds per simulated day.
    foundation::float64 DayLengthSeconds = content::scene_format::DEFAULT_PLAYABLE_DAY_SECONDS;
    foundation::uint64 MoonSourceId = 0;        ///< Stable source identifier of the Moon light, or zero.
    foundation::Array<PlayerEarthLight> Lights; ///< Lights driven by celestial bodies.
};

/// Optional looping stereo music. Strings borrow the decoded snapshot manifest.
struct PlayerAmbienceBinding final
{
    std::string_view Cue;                    ///< AudioContent music ID, empty for a silent World.
    std::string_view Revision;               ///< Lowercase digest naming the adjacent staged content directory.
    foundation::float32 Gain = 1;            ///< Linear multiplier on the music definition's gain.
    foundation::uint32 FadeMilliseconds = 0; ///< Linear fade from silence on first presentation.
    /// Keep this loop through successful World activations until Play stops. The first session loop wins.
    bool IsSessionScoped = false;
};

/// The World's ambience zones and where their cues are staged.
struct PlayerAmbienceZones final
{
    content::ambience::AmbienceZones Zones; ///< Zones that are heard; empty without spatial ambience.
    std::string_view Revision; ///< Lowercase digest naming the adjacent staged content directory of every zone cue.
    /// Local solar hour of the zones when the World runs no day and night cycle, in [0, 24).
    foundation::float64 StartSolarHour = content::ambience::DEFAULT_AMBIENCE_SOLAR_HOUR;
};

/// CPU-owned runtime content, independent of the editor, source files and asset cooker.
/// Object records in Manifest are indexed in Scene.Objects order. Collider indices select that table.
struct PlayableSnapshot final
{
    foundation::parsing::JsonDocument Manifest;           ///< The parsed manifest that string views borrow.
    resources::SceneDefinition Scene;                     ///< The decoded, digest-checked cooked scene.
    graphics::renderer::AtmosphereDescription Atmosphere; ///< Sky and clouds the World authors.
    PlayerEarthSettings Earth;                            ///< Earth observer and celestial lights.
    PlayerAmbienceBinding Ambience;        ///< One World or Play session loop, independent of the scene geometry.
    PlayableRain Rain;                     ///< Shelter and surface settings for the mounted climate.
    PlayerAmbienceZones AmbienceZones;     ///< Spatial ambience mixed at the player's head.
    foundation::Array<PlayerSpawn> Spawns; ///< Spawn points in manifest order.
    foundation::Array<PlayerBehaviorBinding> Behaviors;   ///< Cooked interactions.
    foundation::Array<PlayerSwitchBinding> Switches;      ///< Typed On Interact rules.
    foundation::Array<foundation::uint8> BehaviorPackage; ///< Cooked behavior package bytes, or empty.
    foundation::Array<foundation::usize> ColliderObjects; ///< Scene object indices that collide with the player.
    /// Analytic sources whose authored light component disables raster shadow casting.
    foundation::Array<foundation::uint64> RasterUnshadowedLightIds;
    foundation::Array<PlayerLightFlicker> LightFlickers; ///< Flickering lights.
    foundation::Array<PlayerFixtureGlow>
        FixtureGlows; ///< Lamps that dim with their light; the others keep a constant glow.
    foundation::Array<PlayerFluidSurface> FluidSurfaces; ///< Fluid surface settings.
    /// Collidable voxel grids. Their scene objects are not in ColliderObjects: the cells collide.
    foundation::Array<PlayerVoxelGrid> VoxelGrids;
    /// The World's validated cooked climate; empty when the World authors no climate.
    gameplay::weather::Climate Climate;
    /// Saved weather state Play starts in, checked against Climate; empty for the climate's authored baseline.
    foundation::Array<foundation::uint8> WeatherStart;
    /// Optional cooked sequence bindings. Older readers discard the optional entity member.
    foundation::Array<PlayerSequenceBinding> Sequences;
    /// Lighting hash-matched to this snapshot. Empty when unavailable or rejected.
    PlayableLighting Lighting;
};

/// Longest renderer name the diagnostic reports, enough to name any manifest renderer the player
/// rejects (for example "reference"); a longer name is truncated on a UTF-8 boundary.
inline constexpr foundation::usize MAX_PLAYABLE_RENDERER_NAME_BYTES = 64;

/// Why DecodePlayableSnapshot accepted or rejected a .luplay file. An unsupported renderer is a valid
/// manifest the player cannot draw, distinct from an unreadable file the author must prepare again.
enum class PlayableSnapshotStatus : foundation::uint8
{
    Ok,                     ///< The snapshot decoded; outSnapshot holds it.
    Unreadable,             ///< The file is missing, truncated, tampered, or otherwise not a valid snapshot.
    UnsupportedRenderer,    ///< The manifest is well-formed but names a renderer the player cannot draw.
    MissingBehaviorPackage, ///< An entity has an Interact Behavior, but the cooked script package is absent.
};

/// Outcome of DecodePlayableSnapshot. On UnsupportedRenderer, Renderer names the rejected renderer so the
/// caller can tell the author which profile to replace; it is empty for every other status.
struct PlayableSnapshotDiagnostic final
{
    PlayableSnapshotStatus Status = PlayableSnapshotStatus::Unreadable; ///< Why the file was accepted or rejected.
    /// The rejected renderer name on UnsupportedRenderer, truncated to MAX_PLAYABLE_RENDERER_NAME_BYTES; empty
    /// otherwise.
    foundation::StaticString<MAX_PLAYABLE_RENDERER_NAME_BYTES> Renderer;
};

/// Decode one complete .luplay file and report why it was accepted or rejected. Views in the result
/// borrow its owned manifest, never bytes. Failure (including a version, digest, reference, admission or
/// unsupported-renderer error) preserves outSnapshot. On an unsupported renderer the manifest parsed and
/// its renderer is a valid string the player cannot draw; outDiagnostic names it.
/// @param bytes The complete .luplay file.
/// @param outSnapshot Replaced only when the status is Ok.
/// @param outDiagnostic The decode status and, for an unsupported renderer, the rejected renderer name.
void DecodePlayableSnapshot(foundation::BorrowedView<const foundation::uint8> bytes,
                            PlayableSnapshot& outSnapshot,
                            PlayableSnapshotDiagnostic& outDiagnostic) noexcept;

/// Decode one complete .luplay file. Views in the result borrow its owned manifest, never bytes.
/// Failure (including a version, digest, reference or admission error) preserves outSnapshot.
/// @return True when the snapshot decoded; false for every rejection, including an unsupported renderer.
/// Use the three-argument overload to distinguish an unsupported renderer from an unreadable file.
[[nodiscard]] bool DecodePlayableSnapshot(foundation::BorrowedView<const foundation::uint8> bytes,
                                          PlayableSnapshot& outSnapshot) noexcept;

/// Mount the snapshot's climate at Play's fixed tick rate in the weather the World starts in. The session's first tick
/// is then WeatherSimulation::GetTick(), which is nonzero for a World with a starting weather, so measure elapsed Play
/// time from it.
/// @param snapshot Decoded snapshot with a climate.
/// @param outWeather Replaced only on Success.
/// @return InvalidArgument for a snapshot without a climate; otherwise the first failure of mounting or restoring.
[[nodiscard]] gameplay::weather::WeatherSimulationStatus
TryMountPlayableWeather(const PlayableSnapshot& snapshot, gameplay::weather::WeatherSimulation& outWeather) noexcept;
} // namespace ludus::first_person
