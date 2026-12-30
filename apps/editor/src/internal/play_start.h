#pragma once

// The project's saved Play start: which World, controller, spawn and renderer the
// main Play action uses. Private editor header (not installed).
//
// The choice is portable project intent, so it lives beside the project descriptor
// in its own versioned file instead of in editor preferences. Older tools that read
// `ludus.project.json` reject unknown fields, so a separate file keeps their
// descriptor contract unchanged. See docs/architecture/playable-world-workflow.md.

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/base/types.h>

#include <QByteArray>
#include <QList>
#include <QString>

namespace ludus::editor
{
class WorldDocument;

/// Name of the project's saved Play start file, in the directory holding `ludus.project.json`.
inline constexpr const char* PLAY_START_FILE_NAME = "ludus.start.json";
/// The only Play start file version this editor reads and writes.
inline constexpr foundation::uint32 PLAY_START_VERSION = 1;
/// Largest Play start file the editor reads, in bytes.
inline constexpr foundation::int64 MAX_PLAY_START_BYTES = foundation::int64{16} * 1024;
/// Largest project-relative Starting World path, in UTF-8 bytes (the descriptor's path limit).
inline constexpr foundation::usize MAX_PLAY_START_WORLD_BYTES = 4096;
/// Largest spawn entity key, in UTF-8 bytes. World entity keys are UUIDs or short version-1 IDs.
inline constexpr foundation::usize MAX_PLAY_START_SPAWN_BYTES = content::scene_format::MAX_PLAYABLE_SPAWN_KEY_BYTES;
/// Largest renderer name a Play start file may ask for, in UTF-8 bytes, including one Play cannot draw.
inline constexpr foundation::usize MAX_PLAY_START_RENDERER_BYTES = 128;

/// How the player moves. The built-in first-person player is the only controller.
enum class PlayController : foundation::uint8
{
    FirstPerson,
};

/// The renderer the player draws with. The built-in player draws only engine Raster.
enum class PlayRenderer : foundation::uint8
{
    Raster,
};

/// The project's saved Play start, as stored in `ludus.start.json`.
struct PlayStartSettings final
{
    /// Project-relative path of the Starting World, with `/` separators and no `..` segment.
    QString World;
    /// How the player moves.
    PlayController Controller = PlayController::FirstPerson;
    /// Entity key of the First Person Player the game starts at.
    QString Spawn;
    /// The renderer the player draws with.
    PlayRenderer Renderer = PlayRenderer::Raster;

    [[nodiscard]] friend bool operator==(const PlayStartSettings&, const PlayStartSettings&) = default;
};

/// Outcome of reading the project's Play start file.
enum class PlayStartReadStatus : foundation::uint8
{
    /// The project has no Play start file; Play opens Set Up Play.
    Missing,
    /// The file was read and validated.
    Ok,
    /// The file exists but is unreadable, too large or invalid; the error names the problem.
    Invalid,
    /// The file is valid except that it asks for a renderer the built-in player cannot draw. Its World, controller
    /// and spawn are read, with Raster as the renderer Play can use; the error names the requested renderer.
    UnsupportedRenderer,
};

/// The name the file stores for a controller (`firstPerson`).
[[nodiscard]] QString GetPlayControllerName(PlayController controller);
/// The name the file stores for a renderer (`raster`), which is also the preparation renderer name.
[[nodiscard]] QString GetPlayRendererName(PlayRenderer renderer);

/// Check a project-relative Starting World path: nonempty, at most MAX_PLAY_START_WORLD_BYTES, relative,
/// `/`-separated, without `.` or `..` segments, and ending in `.world.json`.
[[nodiscard]] bool IsValidPlayStartWorld(const QString& world);

/// Parse and validate Play start bytes. Unknown fields, other versions and out-of-range values are rejected.
/// @param outUnsupportedRendererOrNull When nonnull, a renderer name other than `raster` (a nonempty string of at
/// most MAX_PLAY_START_RENDERER_BYTES) is accepted: outSettings then uses Raster and this receives the requested
/// name. It is cleared for a `raster` start and left unchanged on failure. When null, such a renderer is rejected.
/// @return True with outSettings replaced; false with outSettings unchanged and outError naming the field.
[[nodiscard]] bool ParsePlayStartSettings(const QByteArray& bytes,
                                          PlayStartSettings& outSettings,
                                          QString& outError,
                                          QString* outUnsupportedRendererOrNull = nullptr);

/// Encode settings in the stable field order, as indented UTF-8 JSON with a trailing newline.
/// @pre The settings are valid (IsValidPlayStartWorld, nonempty bounded spawn).
[[nodiscard]] QByteArray EncodePlayStartSettings(const PlayStartSettings& settings);

/// Read `ludus.start.json` from the project directory root. Missing leaves outSettings unchanged and
/// outError empty; Invalid leaves outSettings unchanged and explains how to repair the file. UnsupportedRenderer
/// replaces outSettings with the file's other choices and Raster, and explains that Set Up Play's **Use Raster for
/// Play** saves them with Raster.
/// @param outUnsupportedRendererOrNull When nonnull, receives the requested renderer name for UnsupportedRenderer
/// and is cleared otherwise.
[[nodiscard]] PlayStartReadStatus ReadPlayStartSettings(const QString& root,
                                                        PlayStartSettings& outSettings,
                                                        QString& outError,
                                                        QString* outUnsupportedRendererOrNull = nullptr);

/// Atomically write `ludus.start.json` in the project directory root. GUI or worker thread; the caller
/// serializes writes. Failure keeps the previous file and explains the failed operation.
[[nodiscard]] bool WritePlayStartSettings(const QString& root, const PlayStartSettings& settings, QString& outError);

/// A First Person Player in a World: a place the game can start.
struct PlaySpawn final
{
    /// The entity key stored as PlayStartSettings::Spawn.
    QString Key;
    /// The entity's name as a list shows it; see WorldDocument::GetEntityChoiceNames.
    QString Name;
};

/// Collect the World's First Person Player entities in document order.
[[nodiscard]] QList<PlaySpawn> CollectPlaySpawns(const WorldDocument& world);

/// Choose the spawn Set Up Play preselects: the saved spawn, then the World selection, then a sole spawn.
/// @return The chosen key, or empty when the author has to choose among several spawns or none exists.
[[nodiscard]] QString ChoosePlaySpawn(const QList<PlaySpawn>& spawns, const QString& saved, const QString& selected);
} // namespace ludus::editor
