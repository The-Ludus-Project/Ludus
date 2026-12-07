#pragma once

// Fractional-origin and baseline-phase sweeps for the installed-SDK UiText fixture (issue #1219).
//
// A short run is drawn ten times through UiText, once per phase, with its whole pen origin moved
// along one axis at tenth-pixel intervals rounded to the fixture raster grid. The glyph quads
// and advances stay fixed. Each glyph's drawn ink and position must follow the phase
// exactly; an independently oversampled outline reference of the same run gives its static offset.
// Contract and recorded results:
// docs/architecture/ui-validation.md#shaped-fractional-origins-and-baseline-phase.

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/text/coverage_atlas.hpp>
#include <ludus/graphics/ui_text/ui_text.hpp>
#include <ludus/ui/context.h>

namespace ludus::sdk_fixture
{
inline constexpr foundation::usize SWEEP_PHASES = 10;
/// Physical target extent of every sweep case: two columns and five rows of phase cells.
inline constexpr foundation::uint32 SWEEP_WIDTH = 96;
inline constexpr foundation::uint32 SWEEP_HEIGHT = 112;
/// Glyphs in the swept run: a capital stem, two narrow stems, a flat-bottomed and two rounded glyphs.
inline constexpr foundation::usize SWEEP_RUN_GLYPHS = 6;
/// Run glyph whose flat bottom sits on the baseline; the rounded glyphs' lower contours are
/// compared with it.
inline constexpr foundation::usize FLAT_GLYPH = 3;
inline constexpr foundation::usize ROUNDED_CAPITAL_GLYPH = 4;
inline constexpr foundation::usize ROUNDED_SMALL_GLYPH = 5;
/// The Noto Sans outline-reference raster size: 30 and 20 samples per pixel for 8 and 12 pixel runs.
inline constexpr foundation::uint32 REFERENCE_RASTER_PIXELS = 240;

enum class SweepAxis : foundation::uint8
{
    /// Move the run's pen origin to the right.
    Horizontal,
    /// Move the run's baseline down.
    Baseline,
};

/// Tight baseline-relative glyph quads for one run at one raster size, as PrepareText returns them.
struct SweepRun final
{
    foundation::core::StaticArray<graphics::text::TextQuad, SWEEP_RUN_GLYPHS> Glyphs;
    foundation::usize GlyphCount = 0;
};

using SweepLabels = foundation::core::StaticArray<graphics::ui_text::Label, SWEEP_PHASES>;

/// Outline coverage of one run glyph in [0, 1] at a point measured in physical pixels from the
/// run's pen origin on the baseline (y down). Called many times per pixel; context is borrowed.
using GlyphCoverage = foundation::float32 (*)(const void* context,
                                              foundation::usize glyph,
                                              foundation::float64 x,
                                              foundation::float64 y);

/// The independent outline reference: a coverage function sampled at phase 0 on a lattice of
/// SamplesPerPixel x SamplesPerPixel points per pixel (1 to 30) fixed to the run's pen origin.
struct OutlineReference final
{
    /// Without a coverage function the outline has no ink and the static offset is not measured.
    GlyphCoverage CoverageOrNull = nullptr;
    /// Borrowed state passed to the coverage function.
    const void* ContextOrNull = nullptr;
    foundation::uint32 SamplesPerPixel = 0;
};

/// Phase measurements of one sweep, in physical pixels and full-coverage pixel equivalents.
/// Positions are glyph coverage centroids for a horizontal sweep and, for a baseline sweep, the
/// height below which an eighth of a glyph's ink lies. The outline moves by exactly the phase.
struct SweepMetrics final
{
    /// Largest number of pixels with drawn ink in one phase cell.
    foundation::usize InkedPixels = 0;
    /// Largest change across phases of the run's ink: the sum of every glyph's coverage separated
    /// from the readback.
    foundation::float64 InkRange = 0;
    /// Largest change across phases of the readback's summed alpha. Where glyph footprints overlap,
    /// the overlay blend composites them, so this includes how their overlap changes with phase.
    foundation::float64 CompositeInkRange = 0;
    /// Largest difference between the run's ink in a phase and the outline's (atlas rasterization,
    /// font hinting and target encoding).
    foundation::float64 InkDifference = 0;
    /// Largest difference between the phase and a glyph's drawn coverage centroid move from phase 0
    /// on the sweep axis.
    foundation::float64 MovementError = 0;
    /// Baseline sweeps: the same difference for each glyph's lower contour. Zero for a horizontal
    /// sweep, whose position is the centroid.
    foundation::float64 ContourMovementError = 0;
    /// Largest change from phase 0 of a distance between two drawn glyphs: adjacent glyphs for a
    /// horizontal sweep, the rounded glyphs from the flat glyph for a baseline sweep.
    foundation::float64 Drift = 0;
    /// Largest phase-0 difference between a drawn glyph's position and its outline's.
    foundation::float64 StaticOffset = 0;
};

/// Physical pen origin of the run in one phase cell.
[[nodiscard]] foundation::math::Vector2 GetSweepOrigin(SweepAxis axis, foundation::usize phase) noexcept;

/// Set a document with one transparent element covering the sweep target at this scale.
[[nodiscard]] bool SetSweepDocument(ui::Context& inoutContext, foundation::float32 scale) noexcept;

/// One white label per phase on the sweep element, all borrowing the run's glyphs.
void MakeSweepLabels(SweepAxis axis, foundation::float32 scale, const SweepRun& run, SweepLabels& outLabels) noexcept;

/// Coverage a drawn glyph contributes at a pixel centre: its gutter-extended quad bilinearly
/// samples the R8 atlas page, as the overlay sampler does. baselineX and baselineY are the label's
/// physical pen origin. Zero outside the glyph's filter footprint.
[[nodiscard]] foundation::float64 SampleDrawnGlyph(const foundation::uint8* atlasCoverage,
                                                   const graphics::text::TextQuad& glyph,
                                                   foundation::float64 baselineX,
                                                   foundation::float64 baselineY,
                                                   foundation::float64 centreX,
                                                   foundation::float64 centreY) noexcept;

/// Measure the RGBA8 readback of the labels MakeSweepLabels made. Each glyph's drawn coverage is
/// separated from the readback's alpha by removing its neighbours' modelled coverage where they
/// overlap, and compared with that glyph's outline.
[[nodiscard]] SweepMetrics MeasureSweep(SweepAxis axis,
                                        const SweepLabels& labels,
                                        const SweepRun& run,
                                        const foundation::uint8* atlasCoverage,
                                        foundation::BorrowedView<const foundation::uint8> pixels,
                                        const OutlineReference& reference) noexcept;

/// Analytic outlines of the copied glyph fixture run, placed at the fixture raster grid positions.
struct FixtureOutline final
{
    foundation::float64 RasterPixels = 0;
    foundation::core::StaticArray<foundation::float64, SWEEP_RUN_GLYPHS> PenX{};
};

/// Rasterize the fixture run at rasterPixels, insert its cells into the atlas and lay out its
/// tight quads. The outline keeps the pen positions for the reference.
[[nodiscard]] graphics::rhi::RasterStatus PrepareFixtureRun(foundation::uint32 rasterPixels,
                                                            graphics::text::CoverageAtlas& inoutAtlas,
                                                            SweepRun& outRun,
                                                            FixtureOutline& outOutline) noexcept;

/// GlyphCoverage for a FixtureOutline context.
[[nodiscard]] foundation::float32
SampleFixtureGlyph(const void* context, foundation::usize glyph, foundation::float64 x, foundation::float64 y) noexcept;
} // namespace ludus::sdk_fixture
