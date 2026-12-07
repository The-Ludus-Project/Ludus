// The horizontal procedure follows the subpixel sampling questions studied by John E. Warnock,
// "The Display of Characters Using Gray Level Sample Arrays", SIGGRAPH 1980,
// https://doi.org/10.1145/800250.807508. The nominal 0.1-pixel step follows Figure 7 and section 2.5
// of Nicolas P. Rougier, "Higher Quality 2D Text Rendering", JCGT 2(1), 2013,
// https://jcgt.org/published/0002/01/04/. Comparing rounded lower contours with a flat-bottomed
// glyph follows section 6 of Roger D. Hersch, "Outline Phase Control for Character
// Rasterization", Eurographics 1988, pp. 401-402. Ludus measures the drawn atlas coverage; it does
// not adopt any of these rasterizers.

#include "ui_phase_sweep.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::sdk_fixture
{
namespace
{
using namespace foundation;
namespace text = graphics::text;
namespace ui_text = graphics::ui_text;
using Status = graphics::rhi::RasterStatus;

constexpr ui::WidgetId SWEEP_ELEMENT = 1;
constexpr uint32 CELL_COLUMNS = 2;
constexpr uint32 CELL_WIDTH = SWEEP_WIDTH / CELL_COLUMNS;
constexpr uint32 CELL_HEIGHT = 22;
static_assert(CELL_HEIGHT * (SWEEP_PHASES / CELL_COLUMNS) <= SWEEP_HEIGHT);
/// Pen origin within a cell at phase 0; the run and its shifted filter footprint fit.
constexpr uint32 RUN_LEFT = 4;
constexpr uint32 RUN_BASELINE = 15;
constexpr float64 PHASE_STEP = 0.1;
// Thanks to the SwiftShader authors, SetupRoutine::generate:
// https://swiftshader.googlesource.com/SwiftShader/+/fdb6700ecb04103b658d2e4623d6bc663ba80ea8/src/Pipeline/SetupRoutine.cpp
// The pinned browser's software rasterizer rounds vertices to sixteenths of a pixel. Keep the
// synthetic pen and the phase offsets on that grid so its pixel oracle can test bilinear filtering.
constexpr float64 SWEEP_SUBPIXELS_PER_PIXEL = 16;
constexpr usize CHANNEL_COUNT = 4;
constexpr usize ALPHA_CHANNEL = CHANNEL_COUNT - 1;
constexpr float64 UNORM_MAX = 255;
constexpr float64 PIXEL_CENTER = 0.5;
/// Pixels around a glyph's tight quad that can hold its filtered ink or outline at any phase.
constexpr int64 SUPPORT_MARGIN = 2;
/// Largest supported outline lattice: samples per pixel and axis.
constexpr uint32 MAX_OUTLINE_SAMPLES = 30;
/// Below this neighbour transmittance a pixel's own coverage cannot be separated from the readback.
constexpr float64 MINIMUM_TRANSMITTANCE = 1 / UNORM_MAX;
/// Fraction of a glyph's ink, counted from the bottom, that defines its lower contour.
constexpr float64 LOWER_CONTOUR_FRACTION = 0.125;
constexpr ui::Color WHITE{1, 1, 1, 1};
constexpr core::StaticArray<usize, 2> ROUNDED_GLYPHS{{ROUNDED_CAPITAL_GLYPH, ROUNDED_SMALL_GLYPH}};

[[nodiscard]] uint32 GetCellLeft(usize phase) noexcept
{
    return static_cast<uint32>(phase % CELL_COLUMNS) * CELL_WIDTH;
}

[[nodiscard]] uint32 GetCellTop(usize phase) noexcept
{
    return static_cast<uint32>(phase / CELL_COLUMNS) * CELL_HEIGHT;
}

[[nodiscard]] float64 RoundToSweepGrid(float64 positionPixel) noexcept
{
    return math::Floor(positionPixel * SWEEP_SUBPIXELS_PER_PIXEL + PIXEL_CENTER) / SWEEP_SUBPIXELS_PER_PIXEL;
}

[[nodiscard]] float64 GetPhaseOffset(usize phase) noexcept
{
    return RoundToSweepGrid(static_cast<float64>(phase) * PHASE_STEP);
}

/// The pen origin of the phase's cell before the phase is applied.
[[nodiscard]] math::Vector2 GetCellOrigin(usize phase) noexcept
{
    return {static_cast<float32>(GetCellLeft(phase) + RUN_LEFT),
            static_cast<float32>(GetCellTop(phase) + RUN_BASELINE)};
}

using Positions = core::StaticArray<core::StaticArray<float64, SWEEP_RUN_GLYPHS>, SWEEP_PHASES>;
using Inks = core::StaticArray<float64, SWEEP_PHASES>;
using Profile = core::StaticArray<float64, CELL_HEIGHT>;

/// One glyph's coverage moments over a phase cell: its mass, first moments and rows.
struct GlyphMoments final
{
    float64 Mass = 0;
    float64 MomentX = 0;
    float64 MomentY = 0;
    Profile Rows{};

    void Add(uint32 column, uint32 row, float64 coverage) noexcept
    {
        Mass += coverage;
        MomentX += coverage * (static_cast<float64>(column) + PIXEL_CENTER);
        MomentY += coverage * (static_cast<float64>(row) + PIXEL_CENTER);
        Rows[row] += coverage;
    }

    /// The coverage centroid on the sweep axis.
    [[nodiscard]] float64 GetCentroid(SweepAxis axis) const noexcept
    {
        if (Mass <= 0)
        {
            return 0;
        }
        return (axis == SweepAxis::Horizontal ? MomentX : MomentY) / Mass;
    }

    /// The centroid for a horizontal sweep; for a baseline sweep the cell-relative height below
    /// which LOWER_CONTOUR_FRACTION of the ink lies.
    [[nodiscard]] float64 GetPosition(SweepAxis axis) const noexcept
    {
        if (Mass <= 0 || axis == SweepAxis::Horizontal)
        {
            return GetCentroid(axis);
        }
        const float64 target = Mass * LOWER_CONTOUR_FRACTION;
        float64 below = 0;
        for (uint32 row = CELL_HEIGHT; row > 0; --row)
        {
            const float64 rowInk = Rows[row - 1];
            if (below + rowInk >= target && rowInk > 0)
            {
                return static_cast<float64>(row) - (target - below) / rowInk;
            }
            below += rowInk;
        }
        return 0;
    }
};

/// One glyph's outline moments from its lattice samples, at sample resolution. They do not depend
/// on the phase: every phase samples the same outline points.
struct OutlineMoments final
{
    float64 Mass = 0;
    float64 MomentX = 0;
    core::StaticArray<float64, usize{CELL_HEIGHT} * MAX_OUTLINE_SAMPLES> Rows{};
    uint32 SamplesPerPixel = 1;

    /// Cell-relative position at phase 0, as GlyphMoments::GetPosition defines it.
    [[nodiscard]] float64 GetPosition(SweepAxis axis) const noexcept
    {
        if (Mass <= 0)
        {
            return 0;
        }
        if (axis == SweepAxis::Horizontal)
        {
            return MomentX / Mass;
        }
        const float64 target = Mass * LOWER_CONTOUR_FRACTION;
        const float64 rowHeight = 1 / static_cast<float64>(SamplesPerPixel);
        float64 below = 0;
        for (usize row = usize{CELL_HEIGHT} * SamplesPerPixel; row > 0; --row)
        {
            const float64 rowInk = Rows[row - 1];
            if (below + rowInk >= target && rowInk > 0)
            {
                return (static_cast<float64>(row) - (target - below) / rowInk) * rowHeight;
            }
            below += rowInk;
        }
        return 0;
    }
};

/// Cell pixels that can hold a glyph's ink: its tight quad around the pen origin plus a margin.
struct PixelRange final
{
    uint32 Left = 0;
    uint32 Top = 0;
    uint32 Right = 0;
    uint32 Bottom = 0;
};

[[nodiscard]] PixelRange GetSupport(const text::TextQuad& glyph, float64 originX, float64 originY) noexcept
{
    const auto clampTo = [](float64 value, uint32 extent) {
        return static_cast<uint32>(math::Clamp(value, 0.0, static_cast<float64>(extent)));
    };
    const math::Vector4& rectangle = glyph.Rectangle;
    return {clampTo(math::Floor(originX + static_cast<float64>(rectangle.X)) - SUPPORT_MARGIN, CELL_WIDTH),
            clampTo(math::Floor(originY + static_cast<float64>(rectangle.Y)) - SUPPORT_MARGIN, CELL_HEIGHT),
            clampTo(math::Floor(originX + static_cast<float64>(rectangle.Z)) + SUPPORT_MARGIN + 1, CELL_WIDTH),
            clampTo(math::Floor(originY + static_cast<float64>(rectangle.W)) + SUPPORT_MARGIN + 1, CELL_HEIGHT)};
}

[[nodiscard]] float64 GetRange(const Inks& ink) noexcept
{
    float64 lowest = ink[0];
    float64 highest = ink[0];
    for (const float64 value : ink)
    {
        lowest = math::Min(lowest, value);
        highest = math::Max(highest, value);
    }
    return highest - lowest;
}

/// Largest change, from phase 0, of the distance between two glyphs' positions.
[[nodiscard]] float64 GetDrift(SweepAxis axis, usize glyphCount, const Positions& positions) noexcept
{
    float64 drift = 0;
    for (usize phase = 1; phase < SWEEP_PHASES; ++phase)
    {
        const core::StaticArray<float64, SWEEP_RUN_GLYPHS>& current = positions[phase];
        const core::StaticArray<float64, SWEEP_RUN_GLYPHS>& first = positions[0];
        if (axis == SweepAxis::Horizontal)
        {
            for (usize glyph = 1; glyph < glyphCount; ++glyph)
            {
                const float64 change = (current[glyph] - current[glyph - 1]) - (first[glyph] - first[glyph - 1]);
                drift = math::Max(drift, math::Abs(change));
            }
            continue;
        }
        for (const usize rounded : ROUNDED_GLYPHS)
        {
            const float64 change = (current[rounded] - current[FLAT_GLYPH]) - (first[rounded] - first[FLAT_GLYPH]);
            drift = math::Max(drift, math::Abs(change));
        }
    }
    return drift;
}

/// Bilinear sample of the R8 atlas page at a texel-space position, as the overlay sampler filters.
/// Taps past the page edge clamp to it.
[[nodiscard]] float64 SampleAtlas(const uint8* coverage, float64 u, float64 v) noexcept
{
    const float64 x = u - PIXEL_CENTER;
    const float64 y = v - PIXEL_CENTER;
    const float64 left = math::Floor(x);
    const float64 top = math::Floor(y);
    const float64 fractionX = x - left;
    const float64 fractionY = y - top;
    const auto texel = [coverage](float64 texelX, float64 texelY) {
        constexpr float64 LAST_TEXEL = text::CoverageAtlas::EXTENT - 1;
        const usize column = static_cast<usize>(math::Clamp(texelX, 0.0, LAST_TEXEL));
        const usize row = static_cast<usize>(math::Clamp(texelY, 0.0, LAST_TEXEL));
        return static_cast<float64>(coverage[row * text::CoverageAtlas::EXTENT + column]) / UNORM_MAX;
    };
    const float64 upper = texel(left, top) * (1 - fractionX) + texel(left + 1, top) * fractionX;
    const float64 lower = texel(left, top + 1) * (1 - fractionX) + texel(left + 1, top + 1) * fractionX;
    return upper * (1 - fractionY) + lower * fractionY;
}

// Analytic outlines of the copied fixture run in em units, y down from the baseline. Each glyph is
// up to four rectangles or one elliptical ring; the rings overshoot the baseline and cap or x
// height as rounded type does.
struct FixtureBox final
{
    float64 Left = 0;
    float64 Top = 0;
    float64 Right = 0;
    float64 Bottom = 0;
};

struct FixtureRing final
{
    float64 CentreX = 0;
    float64 CentreY = 0;
    float64 OuterX = 0;
    float64 OuterY = 0;
    float64 InnerX = 0;
    float64 InnerY = 0;
};

constexpr usize MAX_FIXTURE_BOXES = 4;

struct FixtureShape final
{
    float64 Advance = 0;
    core::StaticArray<FixtureBox, MAX_FIXTURE_BOXES> Boxes{};
    usize BoxCount = 0;
    bool HasRing = false;
    FixtureRing Ring{};
};

constexpr usize FIXTURE_SHAPES = 5;
// clang-format off
constexpr core::StaticArray<FixtureShape, FIXTURE_SHAPES> SHAPES{{
    {0.29, {{{0.09, -0.714, 0.2, 0}}}, 1, false, {}},                                     // I
    {0.27, {{{0.08, -0.76, 0.19, 0}}}, 1, false, {}},                                     // l
    {0.6, {{{0.09, -0.714, 0.2, 0}, {0.09, -0.714, 0.53, -0.616}, {0.09, -0.41, 0.48, -0.315}, {0.09, -0.098, 0.54, 0}}},
     MAX_FIXTURE_BOXES, false, {}},                                                       // E
    {0.78, {}, 0, true, {0.39, -0.357, 0.33, 0.372, 0.215, 0.287}},                        // O
    {0.6, {}, 0, true, {0.3, -0.268, 0.25, 0.283, 0.15, 0.2}},                             // o
}};
// clang-format on
/// The run "IllEOo": fixture shape per run glyph.
constexpr core::StaticArray<uint32, SWEEP_RUN_GLYPHS> RUN_SHAPES{{0, 1, 1, 2, 3, 4}};
constexpr uint64 FIXTURE_FONT_VERSION = 1;
/// Samples per pixel and axis when rasterizing the fixture's atlas bitmaps.
constexpr uint32 BITMAP_SAMPLES = 16;
constexpr uint32 MAX_BITMAP_EXTENT = 16;
constexpr float64 UNITS_PER_PIXEL = 64;

[[nodiscard]] bool IsInsideEllipse(float64 x, float64 y, float64 radiusX, float64 radiusY) noexcept
{
    const float64 u = x / radiusX;
    const float64 v = y / radiusY;
    return u * u + v * v < 1;
}

[[nodiscard]] bool IsInsideShape(const FixtureShape& shape, float64 x, float64 y) noexcept
{
    for (usize index = 0; index < shape.BoxCount; ++index)
    {
        const FixtureBox& box = shape.Boxes[index];
        if (x >= box.Left && x < box.Right && y >= box.Top && y < box.Bottom)
        {
            return true;
        }
    }
    if (shape.HasRing == false)
    {
        return false;
    }
    const FixtureRing& ring = shape.Ring;
    const float64 relativeX = x - ring.CentreX;
    const float64 relativeY = y - ring.CentreY;
    return IsInsideEllipse(relativeX, relativeY, ring.OuterX, ring.OuterY) == true &&
           IsInsideEllipse(relativeX, relativeY, ring.InnerX, ring.InnerY) == false;
}

/// Em-unit bounds of a shape: (left, top, right, bottom).
[[nodiscard]] FixtureBox GetShapeBounds(const FixtureShape& shape) noexcept
{
    if (shape.HasRing == true)
    {
        const FixtureRing& ring = shape.Ring;
        return {ring.CentreX - ring.OuterX,
                ring.CentreY - ring.OuterY,
                ring.CentreX + ring.OuterX,
                ring.CentreY + ring.OuterY};
    }
    FixtureBox bounds = shape.Boxes[0];
    for (usize index = 1; index < shape.BoxCount; ++index)
    {
        const FixtureBox& box = shape.Boxes[index];
        bounds = {math::Min(bounds.Left, box.Left),
                  math::Min(bounds.Top, box.Top),
                  math::Max(bounds.Right, box.Right),
                  math::Max(bounds.Bottom, box.Bottom)};
    }
    return bounds;
}
} // namespace

math::Vector2 GetSweepOrigin(SweepAxis axis, usize phase) noexcept
{
    const math::Vector2 origin = GetCellOrigin(phase);
    const float32 offset = static_cast<float32>(GetPhaseOffset(phase));
    return axis == SweepAxis::Horizontal ? math::Vector2{origin.X + offset, origin.Y}
                                         : math::Vector2{origin.X, origin.Y + offset};
}

bool SetSweepDocument(ui::Context& inoutContext, float32 scale) noexcept
{
    const float32 logicalWidth = static_cast<float32>(SWEEP_WIDTH) / scale;
    const float32 logicalHeight = static_cast<float32>(SWEEP_HEIGHT) / scale;
    ui::Element element;
    element.Id = SWEEP_ELEMENT;
    element.Placement.Width = {logicalWidth, ui::Unit::Pixels};
    element.Placement.Height = {logicalHeight, ui::Unit::Pixels};
    return inoutContext.TrySetDocument({&element, 1}, {{0, 0, logicalWidth, logicalHeight}}) == ui::Status::Ok;
}

void MakeSweepLabels(SweepAxis axis, float32 scale, const SweepRun& run, SweepLabels& outLabels) noexcept
{
    for (usize phase = 0; phase < SWEEP_PHASES; ++phase)
    {
        // Logical offsets: UiText maps them to physical pixels with the surface scale, so the
        // fractional scale case also exercises that mapping.
        const math::Vector2 origin = GetSweepOrigin(axis, phase);
        ui_text::Label& label = outLabels[phase];
        label.Element = SWEEP_ELEMENT;
        label.Glyphs = {run.Glyphs.GetData(), run.GlyphCount};
        label.OffsetX = origin.X / scale;
        label.BaselineY = origin.Y / scale;
        label.Color = WHITE;
        label.Scale = scale;
    }
}

float64 SampleDrawnGlyph(const uint8* atlasCoverage,
                         const text::TextQuad& glyph,
                         float64 baselineX,
                         float64 baselineY,
                         float64 centreX,
                         float64 centreY) noexcept
{
    const float64 left = baselineX + static_cast<float64>(glyph.Rectangle.X);
    const float64 top = baselineY + static_cast<float64>(glyph.Rectangle.Y);
    const float64 right = baselineX + static_cast<float64>(glyph.Rectangle.Z);
    const float64 bottom = baselineY + static_cast<float64>(glyph.Rectangle.W);
    if (right <= left || bottom <= top)
    {
        return 0;
    }
    // The bitmap maps linearly onto its cell interior. Bilinear filtering spreads each texel over
    // its neighbours, so the filtered glyph has ink up to one texel outside the bitmap rectangle;
    // the transparent gutter around every cell keeps neighbouring cells out of that band. Pixel
    // centres in the band sample the cell, others none.
    const float64 extent = static_cast<float64>(text::CoverageAtlas::EXTENT);
    const float64 uvLeft = static_cast<float64>(glyph.Uv.X) * extent;
    const float64 uvTop = static_cast<float64>(glyph.Uv.Y) * extent;
    const float64 uvRight = static_cast<float64>(glyph.Uv.Z) * extent;
    const float64 uvBottom = static_cast<float64>(glyph.Uv.W) * extent;
    const float64 u = uvLeft + (centreX - left) * (uvRight - uvLeft) / (right - left);
    const float64 v = uvTop + (centreY - top) * (uvBottom - uvTop) / (bottom - top);
    if (u < uvLeft - 1 || u >= uvRight + 1 || v < uvTop - 1 || v >= uvBottom + 1)
    {
        return 0;
    }
    return SampleAtlas(atlasCoverage, u, v);
}

SweepMetrics MeasureSweep(SweepAxis axis,
                          const SweepLabels& labels,
                          const SweepRun& run,
                          const uint8* atlasCoverage,
                          BorrowedView<const uint8> pixels,
                          const OutlineReference& reference) noexcept
{
    const uint32 samples = math::Clamp(reference.SamplesPerPixel, 1U, MAX_OUTLINE_SAMPLES);
    const float64 sampleWeight = 1 / static_cast<float64>(samples * samples);
    // The outline at phase 0, from its lattice samples in the first cell.
    core::StaticArray<float64, SWEEP_RUN_GLYPHS> outline{};
    float64 outlineInk = 0;
    const usize outlineGlyphs = reference.CoverageOrNull != nullptr ? run.GlyphCount : 0;
    for (usize glyph = 0; glyph < outlineGlyphs; ++glyph)
    {
        OutlineMoments moments;
        moments.SamplesPerPixel = samples;
        const PixelRange support = GetSupport(run.Glyphs[glyph], RUN_LEFT, RUN_BASELINE);
        for (uint32 y = support.Top; y < support.Bottom; ++y)
        {
            for (uint32 row = 0; row < samples; ++row)
            {
                const int64 sampleRow = (int64{y} - RUN_BASELINE) * samples + row;
                const float64 sampleY = (static_cast<float64>(sampleRow) + PIXEL_CENTER) / samples;
                for (uint32 x = support.Left; x < support.Right; ++x)
                {
                    for (uint32 column = 0; column < samples; ++column)
                    {
                        const int64 sampleColumn = (int64{x} - RUN_LEFT) * samples + column;
                        const float64 sampleX = (static_cast<float64>(sampleColumn) + PIXEL_CENTER) / samples;
                        const float64 coverage =
                            static_cast<float64>(
                                reference.CoverageOrNull(reference.ContextOrNull, glyph, sampleX, sampleY)) *
                            sampleWeight;
                        moments.Mass += coverage;
                        moments.MomentX += coverage * (sampleX + RUN_LEFT);
                        moments.Rows[usize{y} * samples + row] += coverage;
                    }
                }
            }
        }
        outline[glyph] = moments.GetPosition(axis);
        outlineInk += moments.Mass;
    }
    Positions drawn{};
    Positions centroids{};
    Inks compositeInk{};
    Inks glyphInk{};
    usize inkedPixels = 0;
    for (usize phase = 0; phase < SWEEP_PHASES; ++phase)
    {
        const uint32 cellLeft = GetCellLeft(phase);
        const uint32 cellTop = GetCellTop(phase);
        const auto getAlpha = [&pixels, cellLeft, cellTop](uint32 x, uint32 y) {
            return static_cast<float64>(
                       pixels[(usize{cellTop + y} * SWEEP_WIDTH + cellLeft + x) * CHANNEL_COUNT + ALPHA_CHANNEL]) /
                   UNORM_MAX;
        };
        // The drawn origin as UiText computes it from the logical label offsets.
        const float64 scale = static_cast<float64>(labels[phase].Scale);
        const float64 drawnX = static_cast<float64>(labels[phase].OffsetX) * scale - cellLeft;
        const float64 drawnY = static_cast<float64>(labels[phase].BaselineY) * scale - cellTop;
        usize cellInkedPixels = 0;
        for (uint32 y = 0; y < CELL_HEIGHT; ++y)
        {
            for (uint32 x = 0; x < CELL_WIDTH; ++x)
            {
                const float64 alpha = getAlpha(x, y);
                compositeInk[phase] += alpha;
                cellInkedPixels += alpha > 0 ? 1 : 0;
            }
        }
        inkedPixels = math::Max(inkedPixels, cellInkedPixels);
        for (usize glyph = 0; glyph < run.GlyphCount; ++glyph)
        {
            GlyphMoments moments;
            const PixelRange support = GetSupport(run.Glyphs[glyph], drawnX, drawnY);
            for (uint32 y = support.Top; y < support.Bottom; ++y)
            {
                for (uint32 x = support.Left; x < support.Right; ++x)
                {
                    const float64 centreX = static_cast<float64>(x) + PIXEL_CENTER;
                    const float64 centreY = static_cast<float64>(y) + PIXEL_CENTER;
                    const float64 own =
                        SampleDrawnGlyph(atlasCoverage, run.Glyphs[glyph], drawnX, drawnY, centreX, centreY);
                    if (own <= 0)
                    {
                        continue;
                    }
                    // Separate this glyph from the readback: the overlay blend composites glyphs
                    // over each other, so remove the neighbours' modelled transmittance.
                    float64 transmittance = 1;
                    for (usize other = 0; other < run.GlyphCount; ++other)
                    {
                        if (other != glyph)
                        {
                            transmittance *=
                                1 -
                                SampleDrawnGlyph(atlasCoverage, run.Glyphs[other], drawnX, drawnY, centreX, centreY);
                        }
                    }
                    const float64 coverage = transmittance >= MINIMUM_TRANSMITTANCE
                                                 ? math::Clamp(1 - (1 - getAlpha(x, y)) / transmittance, 0.0, 1.0)
                                                 : own;
                    moments.Add(x, y, coverage);
                }
            }
            drawn[phase][glyph] = moments.GetPosition(axis);
            centroids[phase][glyph] = moments.GetCentroid(axis);
            glyphInk[phase] += moments.Mass;
        }
    }
    SweepMetrics metrics;
    metrics.InkedPixels = inkedPixels;
    metrics.CompositeInkRange = GetRange(compositeInk);
    metrics.InkRange = GetRange(glyphInk);
    float64 inkDifference = 0;
    for (const float64 ink : glyphInk)
    {
        inkDifference = math::Max(inkDifference, math::Abs(ink - outlineInk));
    }
    metrics.InkDifference = inkDifference;
    metrics.Drift = GetDrift(axis, run.GlyphCount, drawn);
    float64 movementError = 0;
    float64 contourMovementError = 0;
    float64 staticOffset = 0;
    for (usize glyph = 0; glyph < run.GlyphCount; ++glyph)
    {
        if (glyph < outlineGlyphs)
        {
            staticOffset = math::Max(staticOffset, math::Abs(drawn[0][glyph] - outline[glyph]));
        }
        for (usize phase = 1; phase < SWEEP_PHASES; ++phase)
        {
            // The outline moves by exactly the phase.
            const float64 centroidMove = centroids[phase][glyph] - centroids[0][glyph];
            movementError = math::Max(movementError, math::Abs(centroidMove - GetPhaseOffset(phase)));
            if (axis == SweepAxis::Baseline)
            {
                const float64 contourMove = drawn[phase][glyph] - drawn[0][glyph];
                contourMovementError = math::Max(contourMovementError, math::Abs(contourMove - GetPhaseOffset(phase)));
            }
        }
    }
    metrics.MovementError = movementError;
    metrics.ContourMovementError = contourMovementError;
    metrics.StaticOffset = staticOffset;
    return metrics;
}

graphics::rhi::RasterStatus PrepareFixtureRun(uint32 rasterPixels,
                                              text::CoverageAtlas& inoutAtlas,
                                              SweepRun& outRun,
                                              FixtureOutline& outOutline) noexcept
{
    const Status initialized = inoutAtlas.Initialize();
    if (initialized != Status::Ready)
    {
        return initialized;
    }
    const float64 em = static_cast<float64>(rasterPixels);
    core::StaticArray<uint8, usize{MAX_BITMAP_EXTENT} * MAX_BITMAP_EXTENT> bitmap{};
    int64 penUnits = 0;
    outOutline.RasterPixels = em;
    for (usize glyph = 0; glyph < SWEEP_RUN_GLYPHS; ++glyph)
    {
        const uint32 shapeIndex = RUN_SHAPES[glyph];
        const FixtureShape& shape = SHAPES[shapeIndex];
        const FixtureBox bounds = GetShapeBounds(shape);
        // Like an outline rasterizer: the bitmap covers the shape's whole pixels around the pen.
        const int32 left = static_cast<int32>(math::Floor(bounds.Left * em));
        const int32 top = static_cast<int32>(math::Floor(bounds.Top * em));
        const int32 right = static_cast<int32>(-math::Floor(-bounds.Right * em));
        const int32 bottom = static_cast<int32>(-math::Floor(-bounds.Bottom * em));
        const uint32 width = static_cast<uint32>(right - left);
        const uint32 height = static_cast<uint32>(bottom - top);
        if (width > MAX_BITMAP_EXTENT || height > MAX_BITMAP_EXTENT)
        {
            return Status::CapacityExceeded;
        }
        const text::GlyphKey key{FIXTURE_FONT_VERSION, shapeIndex, rasterPixels};
        text::AtlasGlyph cell;
        Status found = inoutAtlas.Find(key, cell);
        if (found == Status::NotReady)
        {
            for (uint32 y = 0; y < height; ++y)
            {
                for (uint32 x = 0; x < width; ++x)
                {
                    uint32 inside = 0;
                    for (uint32 row = 0; row < BITMAP_SAMPLES; ++row)
                    {
                        for (uint32 column = 0; column < BITMAP_SAMPLES; ++column)
                        {
                            const float64 sampleX = (static_cast<float64>(left + static_cast<int32>(x)) +
                                                     (static_cast<float64>(column) + PIXEL_CENTER) / BITMAP_SAMPLES) /
                                                    em;
                            const float64 sampleY = (static_cast<float64>(top + static_cast<int32>(y)) +
                                                     (static_cast<float64>(row) + PIXEL_CENTER) / BITMAP_SAMPLES) /
                                                    em;
                            inside += IsInsideShape(shape, sampleX, sampleY) == true ? 1 : 0;
                        }
                    }
                    const float64 coverage = static_cast<float64>(inside) / (BITMAP_SAMPLES * BITMAP_SAMPLES);
                    bitmap[usize{y} * width + x] = static_cast<uint8>(math::Floor(coverage * UNORM_MAX + PIXEL_CENTER));
                }
            }
            found = inoutAtlas.Insert(key, bitmap.GetData(), usize{width} * height, width, height, left, -top, cell);
        }
        if (found != Status::Ready)
        {
            return found;
        }
        const float64 pen = RoundToSweepGrid(static_cast<float64>(penUnits) / UNITS_PER_PIXEL);
        outOutline.PenX[glyph] = pen;
        const float32 x = static_cast<float32>(pen + cell.BearingLeft);
        const float32 y = -static_cast<float32>(cell.BearingTop);
        outRun.Glyphs[glyph] = {{x, y, x + static_cast<float32>(cell.Width), y + static_cast<float32>(cell.Height)},
                                cell.Uv,
                                static_cast<uint32>(glyph)};
        // Shaped advances are 26.6 units, as HarfBuzz returns them.
        penUnits += static_cast<int64>(math::Floor(shape.Advance * em * UNITS_PER_PIXEL + PIXEL_CENTER));
    }
    outRun.GlyphCount = SWEEP_RUN_GLYPHS;
    return Status::Ready;
}

float32 SampleFixtureGlyph(const void* context, usize glyph, float64 x, float64 y) noexcept
{
    const FixtureOutline& outline = *static_cast<const FixtureOutline*>(context);
    const FixtureShape& shape = SHAPES[RUN_SHAPES[glyph]];
    return IsInsideShape(shape, (x - outline.PenX[glyph]) / outline.RasterPixels, y / outline.RasterPixels) == true ? 1
                                                                                                                    : 0;
}
} // namespace ludus::sdk_fixture
