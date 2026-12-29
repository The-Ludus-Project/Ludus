#include <ludus/content/scene_cook/static_groom.h>

#include "importers/pbrt/pbrt_tokenizer.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/cubic.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <string_view>

// Thanks to Benedikt Bitterli for Hair Curls (CC0), and Matt Pharr, Wenzel Jakob and Greg Humphreys,
// pbrt-v4 Input File Format, https://pbrt.org/fileformat-v4#curve, for the width and B-spline convention.
// This deliberately accepts only the geometry include used by the black lock.
namespace ludus::content::scene_cook
{
namespace
{
using namespace foundation;
using namespace importers::pbrt;
using Controls = StaticArray<math::Vector3, MAX_GROOM_CONTROLS>;
constexpr usize DEGREE = 3;

[[nodiscard]] bool Take(Tokenizer& inoutTokens, TokenKind kind, std::string_view text = {}) noexcept
{
    const Token& token = inoutTokens.GetCurrent();
    return token.Kind == kind && (text.empty() == true || token.Text.GetView() == text) &&
           inoutTokens.Advance() == TokenizerStatus::Ok;
}

[[nodiscard]] bool ReadNumber(Tokenizer& inoutTokens, float32& outValue) noexcept
{
    float64 value = 0;
    if (importers::ParseNumber(inoutTokens.GetCurrent().Text.GetView(), value) == false ||
        Take(inoutTokens, TokenKind::Number) == false)
    {
        return false;
    }
    outValue = static_cast<float32>(value);
    return math::IsFinite(outValue);
}

[[nodiscard]] bool ReadHeader(Tokenizer& inoutTokens) noexcept
{
    return Take(inoutTokens, TokenKind::Word, "Shape") == true &&
           Take(inoutTokens, TokenKind::String, "curve") == true &&
           Take(inoutTokens, TokenKind::String, "string type") == true &&
           Take(inoutTokens, TokenKind::OpenBracket) == true &&
           Take(inoutTokens, TokenKind::String, "cylinder") == true &&
           Take(inoutTokens, TokenKind::CloseBracket) == true &&
           Take(inoutTokens, TokenKind::String, "string basis") == true &&
           Take(inoutTokens, TokenKind::OpenBracket) == true &&
           Take(inoutTokens, TokenKind::String, "bspline") == true &&
           Take(inoutTokens, TokenKind::CloseBracket) == true &&
           Take(inoutTokens, TokenKind::String, "point3 P") == true && Take(inoutTokens, TokenKind::OpenBracket);
}

[[nodiscard]] math::CubicBezier3 ConvertSpan(const Controls& points, usize index) noexcept
{
    constexpr float32 MIDDLE_WEIGHT = 4;
    constexpr float32 END_DIVISOR = MIDDLE_WEIGHT + 2;
    constexpr float32 INTERIOR_DIVISOR = 3;
    const math::Vector3 a = points[index];
    const math::Vector3 b = points[index + 1];
    const math::Vector3 c = points[index + 2];
    const math::Vector3 d = points[index + DEGREE];
    return {{
        (a + MIDDLE_WEIGHT * b + c) / END_DIVISOR,
        (2 * b + c) / INTERIOR_DIVISOR,
        (b + 2 * c) / INTERIOR_DIVISOR,
        (b + MIDDLE_WEIGHT * c + d) / END_DIVISOR,
    }};
}

[[nodiscard]] GroomStatus
ReadShapes(BorrowedView<const uint8> source, BorrowedView<geometry::StrandSpan> destination, usize& outCount) noexcept
{
    importers::MemoryByteSource stream({source.GetDataOrNull(), source.GetSize()});
    Tokenizer tokens(stream);
    if (tokens.Advance() != TokenizerStatus::Ok)
    {
        return GroomStatus::InvalidSource;
    }
    usize count = 0;
    uint32 strand = 0;
    Controls controls;
    while (tokens.GetCurrent().Kind != TokenKind::End)
    {
        if (strand == MAX_GROOM_STRANDS)
        {
            return GroomStatus::CapacityExceeded;
        }
        if (ReadHeader(tokens) == false)
        {
            return GroomStatus::InvalidSource;
        }
        usize size = 0;
        while (tokens.GetCurrent().Kind != TokenKind::CloseBracket)
        {
            if (size == MAX_GROOM_CONTROLS)
            {
                return GroomStatus::CapacityExceeded;
            }
            math::Vector3& control = controls[size++];
            if (ReadNumber(tokens, control.X) == false || ReadNumber(tokens, control.Y) == false ||
                ReadNumber(tokens, control.Z) == false)
            {
                return GroomStatus::InvalidSource;
            }
        }
        float32 width = 0;
        if (size <= DEGREE || Take(tokens, TokenKind::CloseBracket) == false ||
            Take(tokens, TokenKind::String, "float width") == false || Take(tokens, TokenKind::OpenBracket) == false ||
            ReadNumber(tokens, width) == false || width * 0.5F <= 0 || Take(tokens, TokenKind::CloseBracket) == false)
        {
            return GroomStatus::InvalidSource;
        }
        const usize spans = size - DEGREE;
        if (spans > MAX_GROOM_SPANS - count)
        {
            return GroomStatus::CapacityExceeded;
        }
        if (destination.IsEmpty() == false)
        {
            if (count > destination.GetSize() || spans > destination.GetSize() - count)
            {
                return GroomStatus::InvalidSource;
            }
            for (usize i = 0; i < spans; ++i)
            {
                const math::CubicBezier3 curve = ConvertSpan(controls, i);
                if (math::IsFinite(curve.Control[0]) == false || math::IsFinite(curve.Control[1]) == false ||
                    math::IsFinite(curve.Control[2]) == false || math::IsFinite(curve.Control[DEGREE]) == false ||
                    (curve.Control[0] == curve.Control[1] && curve.Control[0] == curve.Control[2] &&
                     curve.Control[0] == curve.Control[DEGREE]))
                {
                    return GroomStatus::InvalidSource;
                }
                destination[count + i] =
                {
                    .CurveWorld = curve,
                    .StartRadiusWorld = width * 0.5F,
                    .EndRadiusWorld = width * 0.5F,
                    .Strand = strand,
                    .Caps = (i == 0 ? geometry::STRAND_START_CAP : 0) | (i + 1 == spans ? geometry::STRAND_END_CAP : 0),
                };
            }
        }
        count += spans;
        ++strand;
    }
    outCount = count;
    return count == 0 ? GroomStatus::InvalidSource : GroomStatus::Ready;
}

[[nodiscard]] bool ReadScalar(parsing::JsonValue value, float32& outResult) noexcept
{
    float64 number = 0;
    if (value.Number(number) == false)
    {
        return false;
    }
    outResult = static_cast<float32>(number);
    return math::IsFinite(outResult);
}

[[nodiscard]] bool ReadTriple(parsing::JsonValue value, math::Vector3& outResult) noexcept
{
    constexpr usize COMPONENTS = 3;
    return value.Count() == COMPONENTS && ReadScalar(value.At(0), outResult.X) == true &&
           ReadScalar(value.At(1), outResult.Y) == true && ReadScalar(value.At(2), outResult.Z);
}

[[nodiscard]] bool ReadColor(parsing::JsonValue value, math::Vector3& outResult) noexcept
{
    return ReadTriple(value, outResult) == true && outResult.X >= 0 && outResult.Y >= 0 && outResult.Z >= 0;
}
} // namespace

bool ReadStaticGroomSettings(parsing::JsonValue member, StaticGroomSettings& outSettings) noexcept
{
    StaticGroomSettings candidate;
    std::string_view path;
    const parsing::JsonValue camera = member.Get("camera");
    if (member.Fields({"source", "absorption", "backlight", "camera"}) == false ||
        member.Get("source").String(path) == false || ValidPath(path) == false || candidate.Source.Set(path) == false ||
        ReadColor(member.Get("absorption"), candidate.Absorption) == false ||
        ReadColor(member.Get("backlight"), candidate.Backlight) == false || candidate.Backlight == math::Vector3{} ||
        camera.Fields({"eye", "span", "near", "far"}) == false ||
        ReadTriple(camera.Get("eye"), candidate.EyeWorld) == false ||
        ReadScalar(camera.Get("span"), candidate.VerticalSpan) == false || candidate.VerticalSpan <= 0 ||
        ReadScalar(camera.Get("near"), candidate.NearPlane) == false || candidate.NearPlane <= 0 ||
        ReadScalar(camera.Get("far"), candidate.FarPlane) == false || candidate.FarPlane <= candidate.NearPlane)
    {
        return false;
    }
    outSettings = candidate;
    return true;
}

GroomStatus CookStaticGroom(BorrowedView<const uint8> source, Array<geometry::StrandSpan>& outSpans) noexcept
{
    if (source.IsValid() == false)
    {
        return GroomStatus::InvalidSource;
    }
    if (source.GetSize() > MAX_GROOM_SOURCE_BYTES)
    {
        return GroomStatus::CapacityExceeded;
    }
    usize count = 0;
    const GroomStatus status = ReadShapes(source, {}, count);
    if (status != GroomStatus::Ready)
    {
        return status;
    }
    Array<geometry::StrandSpan> candidate;
    if (candidate.TryResize(count) == false)
    {
        return GroomStatus::OutOfMemory;
    }
    if (ReadShapes(source, {candidate.GetData(), count}, count) != GroomStatus::Ready || count != candidate.GetSize())
    {
        return GroomStatus::InvalidSource;
    }
    outSpans = Move(candidate);
    return GroomStatus::Ready;
}
} // namespace ludus::content::scene_cook
