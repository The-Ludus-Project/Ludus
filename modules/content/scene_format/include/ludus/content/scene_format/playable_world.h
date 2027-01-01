#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/content/scene_format/limits.h>

#include <string_view>

namespace ludus::content::scene_format
{
/// Additional authored entities beside the imported scene instances in a built-in World.
inline constexpr foundation::int32 MAX_AUTHORED_WORLD_ENTITIES = 128;
/// Total entity keys addressable in one prepared or applied World.
inline constexpr foundation::int32 MAX_WORLD_ENTITIES =
    static_cast<foundation::int32>(IMPORT_LIMITS.Objects) + MAX_AUTHORED_WORLD_ENTITIES;
/// Version of the playable World manifest. One compact JSON line precedes its LUSCN bytes. Version 2 adds the
/// "climate" member: null, or the World's cooked LUWTH climate as lowercase hex "bytes" with its "sha256".
inline constexpr foundation::uint32 PLAYABLE_WORLD_VERSION = 2;
/// Adds the optional compiled interaction behavior package and checked entity bindings.
inline constexpr foundation::uint32 PLAYABLE_WORLD_BEHAVIOR_VERSION = 3;
/// Adds an optional nested flicker record for an authored light. The behavior package remains optional.
inline constexpr foundation::uint32 PLAYABLE_WORLD_LIGHT_FLICKER_VERSION = 4;
/// Adds optional weighted dip variants to a light's flicker record.
inline constexpr foundation::uint32 PLAYABLE_WORLD_WEIGHTED_FLICKER_VERSION = 5;
/// Adds optional light flicker intensity distributions with directly authored brightness probabilities.
inline constexpr foundation::uint32 PLAYABLE_WORLD_FLICKER_INTENSITY_VERSION = 6;
/// Adds an optional shallow-water surface setting on a bound render object.
inline constexpr foundation::uint32 PLAYABLE_WORLD_FLUID_SURFACE_VERSION = 7;
/// Adds a per-surface opt-in to the texture-free Raster Play water material.
inline constexpr foundation::uint32 PLAYABLE_WORLD_PROCEDURAL_WATER_VERSION = 8;
/// Adds sceneBytes to delimit the verified LUSCN before an optional cooked lighting section.
inline constexpr foundation::uint32 PLAYABLE_WORLD_BAKED_LIGHTING_VERSION = 9;
/// Adds the Earth observer and dynamic light bindings. Cooked lighting retains the version 9 layout when present.
inline constexpr foundation::uint32 PLAYABLE_WORLD_DAY_NIGHT_VERSION = 10;
/// Shared World Earth setting that opts in to a running cycle in Play.
inline constexpr char PLAYABLE_DAY_NIGHT_ENABLED[] = "dayNightCycle";
/// Shared World Earth setting for seconds of simulation time per celestial day.
inline constexpr char PLAYABLE_DAY_LENGTH[] = "dayLengthSeconds";
/// Shortest authored day, in simulation seconds.
inline constexpr foundation::float64 MIN_PLAYABLE_DAY_SECONDS = 1;
/// Longest authored day, in simulation seconds.
inline constexpr foundation::float64 MAX_PLAYABLE_DAY_SECONDS = 86400;
/// Initial authored day length used when turning the cycle on.
inline constexpr foundation::float64 DEFAULT_PLAYABLE_DAY_SECONDS = 60;
/// Adds typed World switch rules, with optional day–night bindings and the cooked lighting payload boundary.
inline constexpr foundation::uint32 PLAYABLE_WORLD_SWITCH_VERSION = 11;
/// Adds one stereo music loop and its snapshot-relative AudioContent revision.
inline constexpr foundation::uint32 PLAYABLE_WORLD_AMBIENCE_VERSION = 12;
/// Adds "weatherStart", the saved weather state (LUWST) that Play starts in, as lowercase hex "bytes" with its
/// "sha256". It needs a climate. The other members are those of version 12, except that "ambience" may be null.
inline constexpr foundation::uint32 PLAYABLE_WORLD_WEATHER_START_VERSION = 13;
/// Adds "ambienceZones", the World's ambience zones and the staged revision of their cues. The other members are those
/// of version 13, except that "weatherStart" may be null.
inline constexpr foundation::uint32 PLAYABLE_WORLD_AMBIENCE_ZONES_VERSION = 14;
/// Adds a session-scoped loop. Version 14's ambienceZones member may be null.
inline constexpr foundation::uint32 PLAYABLE_WORLD_SESSION_AMBIENCE_VERSION = 15;
/// Adds "voxelGrids", the World's collidable voxel grids. Their LUVOX assets follow the scene in the payload, which
/// "sceneBytes" always delimits. The other members are those of version 15; "ambience" may be null or name either
/// scope. A World with collidable grids carries no cooked lighting, because Play can edit its geometry.
inline constexpr foundation::uint32 PLAYABLE_WORLD_VOXEL_VERSION = 16;
/// Adds the optional object member PLAYABLE_GLOW_LIGHT. The other members are those of version 16, except that
/// "voxelGrids" may be null. Without grids, "sceneBytes" delimits cooked lighting or is null. Objects of older versions
/// keep a constant glow.
inline constexpr foundation::uint32 PLAYABLE_WORLD_FIXTURE_GLOW_VERSION = 17;
/// Object member naming the "lightSourceId" of the light whose brightness a Display-only lamp's glow follows in Play.
inline constexpr std::string_view PLAYABLE_GLOW_LIGHT = "glowLightSourceId";
/// Most collidable voxel grids in one World.
inline constexpr foundation::usize MAX_PLAYABLE_VOXEL_GRIDS = 16;
/// Largest total size of a World's collidable LUVOX assets.
inline constexpr foundation::usize MAX_PLAYABLE_VOXEL_BYTES = foundation::usize{128} * 1024 * 1024;
/// Value of the optional ambience scope that keeps the first loop across World activations.
inline constexpr char PLAYABLE_AMBIENCE_SESSION[] = "session";
/// Maximum authored fade-in duration for World ambience, in milliseconds.
inline constexpr foundation::uint32 MAX_AMBIENCE_FADE_MILLISECONDS = 60000;
/// Shared authored and prepared field for the optional procedural water material.
inline constexpr char PLAYABLE_FLUID_PROCEDURAL_WATER[] = "proceduralWater";
/// Built-in World component that drives a flat rectangular renderable during Raster Play.
inline constexpr std::string_view PLAYABLE_FLUID_SURFACE = "fluidSurface";
/// Maximum number of simultaneously simulated fluid surfaces in a Raster Play World.
inline constexpr foundation::usize MAX_PLAYABLE_FLUID_SURFACES = 8;
/// Smallest resting depth accepted by a playable fluid surface, in local metres.
inline constexpr foundation::float64 MIN_PLAYABLE_FLUID_DEPTH = 0.05;
/// Largest resting depth accepted by a playable fluid surface, in local metres.
inline constexpr foundation::float64 MAX_PLAYABLE_FLUID_DEPTH = 10;
/// Largest normalized starting wave amplitude, measured as a fraction of resting depth.
inline constexpr foundation::float64 MAX_PLAYABLE_FLUID_INITIAL_WAVE = 0.25;
/// Largest authored momentum damping in inverse seconds.
inline constexpr foundation::float64 MAX_PLAYABLE_FLUID_DAMPING = 2;
/// Largest initial ripple starting the surface motion, in local metres.
inline constexpr foundation::float64 MAX_PLAYABLE_FLUID_RIPPLE_METRES = 0.25;
/// Ordinary default resting depth, in local metres.
inline constexpr foundation::float64 DEFAULT_PLAYABLE_FLUID_DEPTH = 0.5;
/// Ordinary default initial ripple amplitude, in local metres.
inline constexpr foundation::float64 DEFAULT_PLAYABLE_FLUID_RIPPLE_METRES = 0.03;
/// Ordinary default momentum damping, in inverse seconds.
inline constexpr foundation::float64 DEFAULT_PLAYABLE_FLUID_DAMPING = 0.06;
/// Minimum playable rectangular pool width along local X or Z, in mesh-local metres.
inline constexpr foundation::float32 MIN_PLAYABLE_FLUID_PLANE_SPAN = 0.2F;
/// Maximum difference in mesh-local Y across a playable pool's source vertices, in metres.
inline constexpr foundation::float32 PLAYABLE_FLUID_PLANE_TOLERANCE = 0.0001F;
/// Largest saved Play or Release spawn key, in UTF-8 bytes.
inline constexpr foundation::usize MAX_PLAYABLE_SPAWN_KEY_BYTES = 128;
/// Built-in schema component for a project behavior dispatched by a reachable Interact press.
inline constexpr std::string_view PLAYABLE_INTERACT_BEHAVIOR = "interactBehavior";
/// Named actions available to the first-person flashlight binding.
inline constexpr std::string_view PLAYABLE_FLASHLIGHT_ACTION = "Flashlight (F)";
/// Alternate named action for games that reserve F.
inline constexpr std::string_view PLAYABLE_LANTERN_ACTION = "Lantern (L)";
/// Optional Interact Behavior field naming the entity its script may open. Absent for a light-only behavior.
inline constexpr std::string_view PLAYABLE_BEHAVIOR_DOOR = "door";
/// Built-in World component that starts a saved rotation clip on a reachable fresh Interact press.
inline constexpr std::string_view PLAYABLE_INTERACT_SEQUENCE = "interactSequence";
/// Authored and cooked entity field for an On Interact rule.
inline constexpr std::string_view PLAYABLE_ON_INTERACT = "onInteract";
/// Serialized action name for the typed light toggle.
inline constexpr std::string_view PLAYABLE_TOGGLE_LIGHT = "Toggle Light";
/// Light field retaining its normal intensity while starting dark in Play.
inline constexpr std::string_view PLAYABLE_LIGHT_STARTS_OFF = "startsOffInPlay";
/// Smallest accepted distance in metres from the player eye to an interaction origin.
inline constexpr foundation::float32 MIN_PLAYABLE_INTERACT_REACH_METRES = 0.1F;
/// Largest accepted distance in metres from the player eye to an interaction origin.
inline constexpr foundation::float32 MAX_PLAYABLE_INTERACT_REACH_METRES = 10;
/// Fixed session ticks per second of Editor and standalone Play. A playable World's climate durations use it.
inline constexpr foundation::uint32 PLAYABLE_WORLD_TICKS_PER_SECOND = 60;
/// Maximum UTF-8 bytes before the line terminator, independent of the LUSCN version's bundle budget.
inline constexpr foundation::usize MAX_PLAYABLE_MANIFEST_BYTES = foundation::usize{8} * 1024 * 1024;
/// Engine raster renderer supported by the first-person World player.
inline constexpr std::string_view PLAYABLE_RASTER_RENDERER = "raster";
} // namespace ludus::content::scene_format
