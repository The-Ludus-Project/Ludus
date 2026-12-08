#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/static_array.hpp>

#include <QColor>
#include <QList>
#include <QString>
#include <QStringView>

namespace ludus::editor
{
/// A decimal number literal in one line of shader source, as color swatches and numeric
/// scrubbing (code editor M7, CE15) read it. The value is exact: Units is the literal's value
/// times 10^Decimals, so "-0.25f" is Units -25 with Decimals 2.
struct CodeNumberLiteral final
{
    foundation::int32 Start = 0; ///< Column of the sign, or of the first digit or point.
    foundation::int32 End = 0;   ///< Column after the suffix.
    foundation::int64 Units = 0;
    foundation::int32 Decimals = 0;
    bool HasPoint = false;      ///< A floating-point literal ("1.", "0.5", ".5").
    bool CanBeNegative = false; ///< The literal has a sign, or a sign can be written before it.
    bool IsUnsigned = false;    ///< The suffix names an unsigned integer ("2u").
    QString Suffix;             ///< Type suffix kept as written ("f", "h", "u", "lf").
};

/// Most color components a constructor has (`float4`).
constexpr foundation::usize MAX_CODE_COLOR_COMPONENTS = 4;

/// A color constructor such as `float3(0.8, 0.1, 0.1)` whose arguments are all number literals
/// and whose value is assigned to, or initializes, a name ending in Color or Colour.
struct CodeColorLiteral final
{
    foundation::int32 Start = 0; ///< Column of the constructor's type name.
    foundation::int32 End = 0;   ///< Column after the closing parenthesis.
    foundation::int32 ComponentCount = 0;
    foundation::StaticArray<CodeNumberLiteral, MAX_CODE_COLOR_COMPONENTS> Components;
};

/// Pixels the pointer moves for one scrub step.
constexpr foundation::int32 CODE_SCRUB_PIXELS_PER_STEP = 4;

/// The scrubbable number literal at `column` of `line`: one whose span, suffix included,
/// contains the column or ends at it. Identifiers, comments after `//`, strings, hexadecimal
/// literals, exponents and literals with more than 15 digits are not scrubbable. False, leaving
/// outLiteral unchanged, when there is none.
[[nodiscard]] bool FindCodeNumberLiteral(QStringView line, foundation::int32 column, CodeNumberLiteral& outLiteral);

/// The color constructors of `line`, in order. A constructor is a color when it names a Slang
/// color alias (`ColorRgb(...)`, `ColorRgba(...)`), or when it is a vector constructor assigned
/// to a color declaration (`ColorRgb tint = float3(...)`, LUSL
/// `float32x3<LinearRgb> tint = float32x3(...)`) or to a name ending in Color or Colour. Slang
/// (`float3`, `float4`, `half3`, `half4`) and LUSL (`float32x3`, `float32x4`, `float16x3`,
/// `float16x4`) vector spellings are recognized; the arguments must be exactly one number literal
/// per component.
[[nodiscard]] QList<CodeColorLiteral> FindCodeColorLiterals(QStringView line);

/// The text that replaces `literal` after a scrub of `deltaPixels` (positive to the right):
/// one step of the literal's last decimal per CODE_SCRUB_PIXELS_PER_STEP pixels. Shift adds a
/// decimal to a floating-point literal for finer steps; Control steps ten times as far. The
/// value stays at or above zero when the literal cannot take a sign or is unsigned. The suffix
/// and the literal's floating-point form are kept.
[[nodiscard]] QString ComputeScrubbedCodeNumber(const CodeNumberLiteral& literal,
                                                foundation::int32 deltaPixels,
                                                Qt::KeyboardModifiers modifiers);

/// The value of one component as a float64.
[[nodiscard]] foundation::float64 GetCodeNumberValue(const CodeNumberLiteral& literal);

/// The scale that brings the brightest of the color's red, green and blue components to 1,
/// or 1 when none is above 1. The picker shows and edits the color divided by it, so HDR
/// colors keep their intensity.
[[nodiscard]] foundation::float64 GetCodeColorIntensity(const CodeColorLiteral& color);

/// The display (sRGB) color a swatch shows. The components are linear RGB, as the renderer
/// reads them; red, green and blue are divided by `intensity` and clamped to 0 to 1, and the
/// fourth component, when present, is the alpha.
[[nodiscard]] QColor GetCodeColorDisplay(const CodeColorLiteral& color, foundation::float64 intensity);

/// The replacement for the color's span of `line` that holds `display` converted back to
/// linear RGB and multiplied by `intensity`, with alpha for a four-component color. Each
/// component is written with three decimals at most, keeping its suffix and the text between
/// components.
[[nodiscard]] QString FormatCodeColorLiteral(QStringView line,
                                             const CodeColorLiteral& color,
                                             const QColor& display,
                                             foundation::float64 intensity);
} // namespace ludus::editor
