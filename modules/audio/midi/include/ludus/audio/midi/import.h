#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>

#include <ludus/audio/midi/render.h>
#include <ludus/audio/source_import/source_replacement.h>
#include <ludus/content/content.h>

#include <string_view>

namespace ludus::audio::midi
{
/// Version of recipe.json and of the key computed from it.
inline constexpr uint32 RECIPE_VERSION = 1;
/// Name that selects the built-in instruments in requests and recipes.
inline constexpr std::string_view STARTER_BANK_NAME = "starter-v1";
/// Combined encoded bytes of the samples copied into one revision. Leaves room for float WAV
/// sources, which are twice the size of the decoded PCM16 limit.
inline constexpr usize MAX_SNAPSHOT_BYTES = 2 * MAX_BANK_BYTES;
/// Rendered audio within a revision directory, named by the catalog row.
inline constexpr std::string_view MIX_FILE = "mix.wav";
/// Captured Standard MIDI File within a revision directory.
inline constexpr std::string_view SCORE_FILE = "score.mid";
/// Saved recipe within a revision directory. Written last, so its presence marks a complete revision.
inline constexpr std::string_view RECIPE_FILE = "recipe.json";
/// Captured project bank within a revision directory. Samples keep their relative paths beside it.
inline constexpr std::string_view BANK_FILE = "bank/bank.json";

/// One bank sample copied into a revision.
struct RecipeSample final
{
    ludus::content::ResourcePath Path; ///< As written in the bank manifest.
    ludus::content::Digest Revision;   ///< SHA-256 of the encoded file.
};

/// Everything that determines a render. Host paths and times are not recorded.
/// Version 1 always selects all 16 channels and has no patch overrides. Both are stored and hashed.
struct Recipe final
{
    uint32 Renderer = RENDERER_VERSION;      ///< Renderer that produced the audio.
    uint32 Gain = UNITY_GAIN;                ///< Master linear thousandths.
    bool IsStarterBank = true;               ///< Built-in instruments, otherwise a captured project bank.
    ludus::content::Digest Score;            ///< SHA-256 of the captured MIDI file.
    ludus::content::Digest Bank;             ///< SHA-256 of the manifest, or of the starter patches and samples.
    foundation::Array<RecipeSample> Samples; ///< Project bank samples in ascending path order.
    uint64 Frames = 0;                       ///< Stereo frames in the rendered WAV.
    ludus::content::Digest Wav;              ///< SHA-256 of the rendered WAV file.
};

/// Compute the revision key over a canonical, length-delimited encoding of every recipe field.
[[nodiscard]] ludus::content::Digest ComputeRecipeKey(const Recipe& recipe) noexcept;
/// Encode canonical recipe JSON. Failure preserves outBytes.
[[nodiscard]] ludus::content::Status WriteRecipe(const Recipe& recipe, ludus::content::Bytes& outBytes) noexcept;
/// Decode a strict version 1 recipe. Unknown fields and other schema versions are Unsupported.
/// A recipe from another renderer version is valid. Failure preserves outRecipe.
[[nodiscard]] ludus::content::Status ReadRecipe(std::string_view json, Recipe& outRecipe) noexcept;

/// Inputs for one import. Views are borrowed for the call. Empty Score or Bank reuse the capture of
/// the active revision, so an ID alone rebuilds it.
struct ImportRequest final
{
    std::string_view Content; ///< Trusted existing content directory.
    std::string_view Id;      ///< Stable audio source ID to add or replace.
    std::string_view Project; ///< Trusted root for Score, Bank and bank samples.
    std::string_view Score;   ///< Project-relative MIDI file, or empty for the saved score.
    std::string_view Bank;    ///< STARTER_BANK_NAME, a project-relative manifest, or empty for the saved bank.
    bool HasGain = false;     ///< Use Gain instead of the saved gain.
    uint32 Gain = UNITY_GAIN; ///< Master linear thousandths when HasGain is set.
    /// Report the candidate without creating a file.
    bool IsDryRun = false;
    /// Replace audio that the saved recipe no longer reproduces, after comparing both renders.
    bool ShouldAcceptRenderer = false;
    /// Catalog digest that the caller last displayed.
    const ludus::content::Digest* ExpectedCatalogOrNull = nullptr;
};

/// Measurements and provenance of an import attempt. Fields after a failing stage keep their defaults.
struct ImportReport final
{
    source_import::ImportOutcome Outcome; ///< Same stage, location and remedy for every host.
    RenderReport Render;                  ///< Structured location and measurements from the renderer.
    Recipe Settings;                      ///< Resolved recipe of the candidate.
    ludus::content::Digest Key;           ///< Revision key of the candidate.
    ludus::content::ResourcePath Path;    ///< Catalog path of the candidate audio.
    bool HasPrevious = false;             ///< The ID already had a valid recipe.
    Recipe Previous;                      ///< Recipe of the replaced revision when HasPrevious is set.
    bool IsReproduced = false;            ///< Candidate and previous audio have the same digest.
};

/// Render a score and publish it as an audio source with its complete recipe.
///
/// Runs synchronously on a host worker without a device, user interface or network. The revision
/// directory holds the audio, captured score, bank manifest, sample snapshots and recipe. Publishing
/// goes through source_import::SourceReplacement, so saved loops are checked first and Music
/// documents are never rewritten. Any failure keeps the active catalog.
/// @param request Inputs and choices for this attempt. Everything it borrows must outlive the call.
/// @param callbacks Cancellation, progress and publication hooks. RecheckInputsOrNull runs before
/// this function compares the captured project files with their current bytes.
[[nodiscard]] ImportReport ImportScore(const ImportRequest& request,
                                       const source_import::ImportCallbacks& callbacks = {}) noexcept;
} // namespace ludus::audio::midi
