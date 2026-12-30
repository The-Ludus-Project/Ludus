#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>

#include <ludus/audio/midi/score.h>
#include <ludus/content/content.h>

namespace ludus::audio::midi
{
/// Fixed-point mix and PCM encoding revision, independent of the bank schema.
inline constexpr uint32 RENDERER_VERSION = 1;
/// Supported project instrument map revision.
inline constexpr uint32 BANK_VERSION = 1;
/// Maximum polyphony, including pedal-held and releasing voices.
inline constexpr usize MAX_VOICES = 64;
/// Maximum release length or one-shot duration, in 48 kHz frames.
inline constexpr uint32 MAX_TAIL_FRAMES = 2 * DEFAULT_SAMPLE_RATE;
/// Maximum combined mono PCM16 sample storage per bank.
inline constexpr usize MAX_BANK_BYTES = usize{32} * 1024 * 1024;
/// Maximum number of distinct mapping rows.
inline constexpr usize MAX_PATCHES = 256;
/// Unity linear gain in thousandths.
inline constexpr uint32 UNITY_GAIN = 1000;

/// One pinned, mono 48 kHz sample and its mapping. A channel-specific row overrides a generic row.
struct Patch final
{
    uint16 Bank = 0;                     ///< Latched 14-bit bank number.
    uint8 Channel = 0;                   ///< Zero for the default map, otherwise a channel override from 1 through 16.
    bool IsDrum = false;                 ///< One-shot percussion on channel 10, pitched program elsewhere.
    uint8 Number = 0;                    ///< Program or percussion key, zero-based.
    uint8 Root = 0;                      ///< Key that plays pitched PCM at its original rate.
    uint32 Gain = UNITY_GAIN;            ///< Linear thousandths, at most unity.
    uint32 Attack = 0;                   ///< Linear fade-in frames up to MAX_TAIL_FRAMES.
    uint32 Release = 0;                  ///< Linear fade-out frames, zero for one-shots.
    uint32 Begin = 0;                    ///< First sample frame in the sustain loop.
    uint32 End = 0;                      ///< Exclusive loop end, both endpoints zero for no loop.
    ludus::content::ResourcePath Sample; ///< Project-relative source or starter timbre name.
    foundation::Array<foundation::int16> Pcm; ///< Owned mono PCM, beginning at the attack.
};

/// Immutable during a render. Keep the manifest and source files for rebuilding a project bank.
struct Bank final
{
    ludus::content::MessageText Origin; ///< Authorship or source credit.
    ludus::content::MessageText Terms;  ///< Reuse and distribution terms supplied by the author.
    foundation::Array<Patch> Patches;   ///< Unique channel, bank, kind and number combinations.
};

/// Construct the original, MIT-licensed starter-v1 samples with no I/O. Failure preserves inoutBank.
[[nodiscard]] Diagnostic MakeStarterBank(Bank& inoutBank) noexcept;

/// Parse versioned JSON and decode project-relative WAV or FLAC samples under a trusted root.
/// Borrow both views unchanged during this synchronous worker call. The root excludes a terminating
/// NUL. Poll between samples and decode chunks. Failure preserves inoutBank and identifies the
/// offending zero-based row in Source.Ordinal for patch errors.
[[nodiscard]] Diagnostic ReadBank(foundation::BorrowedView<const char> root,
                                  foundation::BorrowedView<const uint8> manifest,
                                  Bank& inoutBank,
                                  Cancellation cancellation = {}) noexcept;

/// Per-render controls. Loop ticks annotate the rendered source without changing its samples.
struct RenderOptions final
{
    uint32 Gain = UNITY_GAIN;                    ///< Master linear thousandths, at most unity.
    uint32 BlockFrames = CONTROL_QUANTUM_FRAMES; ///< Cancellation interval from 1 through COLD_DECODE_UNIT_FRAMES.
    bool HasLoop = false;                        ///< Validate a proposed half-open Music loop.
    uint64 BeginTick = 0;                        ///< First included tick.
    uint64 EndTick = 0;                          ///< First excluded tick.
};

/// Owned measurements, including the unclamped peak on clipping failure.
struct RenderReport final
{
    Diagnostic Error;                  ///< Ok only after a complete and unclipped render.
    uint64 Frames = 0;                 ///< Output frames including tails on success.
    uint64 LoopBegin = 0;              ///< Inclusive source frame when a loop was requested.
    uint64 LoopEnd = 0;                ///< Exclusive source frame when a loop was requested.
    uint32 Peak = 0;                   ///< Maximum absolute rounded PCM unit over both channels before saturation.
    uint32 SuggestedGain = UNITY_GAIN; ///< Conservative master gain in thousandths on clipping.
    uint32 UnmatchedReleases = 0;      ///< Note-offs without a corresponding key press.
    bool HasLoopCarry = false;         ///< Keys, pedals or audible tails cross a proposed loop boundary.
    uint16 BankNumber = 0;             ///< Latched bank for a missing patch.
    uint8 Channel = 0;                 ///< One-based channel for a missing patch.
    uint8 Number = 0;                  ///< Missing program or percussion key.
};

/// Render a successful ReadScore result and a prepared bank on a host worker. Borrow inputs
/// unchanged for this call. Poll cancellation between blocks and events. Replace inoutWav with
/// canonical stereo 48 kHz PCM16 WAV bytes only on success. Failure preserves the prior render.
[[nodiscard]] RenderReport RenderScore(const Score& score,
                                       const Bank& bank,
                                       foundation::Array<uint8>& inoutWav,
                                       RenderOptions options = {},
                                       Cancellation cancellation = {}) noexcept;
} // namespace ludus::audio::midi
