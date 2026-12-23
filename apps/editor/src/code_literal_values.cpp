#include "internal/code_literal_values.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::editor
{
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::int64;
using foundation::StaticArray;
using foundation::uint8;
using foundation::usize;
namespace math = foundation::math;

namespace
{
/// Digits a scrubbable literal may hold, so its exact value fits int64 and float64.
constexpr int32 MAX_LITERAL_DIGITS = 15;
/// Decimals a picked color component is written with at most; an 8-bit picker step is ~0.004.
constexpr int32 PICKED_DECIMALS = 3;
constexpr int64 DECIMAL_BASE = 10;
/// Control steps a scrub this many times as far.
constexpr int64 COARSE_STEP_UNITS = 10;
constexpr usize ALPHA_COMPONENT = 3;

constexpr usize COLOR_TYPE_COUNT = 8;
constexpr StaticArray<QStringView, COLOR_TYPE_COUNT> COLOR_TYPES = {
    QStringView(u"float3"),
    QStringView(u"float4"),
    QStringView(u"half3"),
    QStringView(u"half4"),
    QStringView(u"float32x3"),
    QStringView(u"float32x4"),
    QStringView(u"float16x3"),
    QStringView(u"float16x4"),
};

/// The Slang color aliases of FoundationMath's math.slang, with their component counts: their
/// constructors and the values declared with them are colors whatever their names.
constexpr usize COLOR_ALIAS_COUNT = 2;
constexpr StaticArray<QStringView, COLOR_ALIAS_COUNT> COLOR_ALIASES = {
    QStringView(u"ColorRgb"),
    QStringView(u"ColorRgba"),
};
constexpr StaticArray<int32, COLOR_ALIAS_COUNT> COLOR_ALIAS_COMPONENTS = {3, 4};
/// The LUSL space that tags a color (`float32x3<LinearRgb>`), declared in foundation_math.luslh.
constexpr QStringView COLOR_SPACE = u"LinearRgb";

enum class TokenKind : uint8
{
    Identifier,
    Number,
    Punctuation,
};

struct Token final
{
    TokenKind Kind = TokenKind::Punctuation;
    int32 Start = 0;
    int32 End = 0;
    QChar Punctuation;
    bool IsScrubbable = false;
    CodeNumberLiteral Number;
};

bool IsDigit(QChar character)
{
    return character >= QLatin1Char('0') && character <= QLatin1Char('9');
}

bool IsIdentifierStart(QChar character)
{
    return character.isLetter() == true || character == QLatin1Char('_');
}

bool IsIdentifierPart(QChar character)
{
    return character.isLetterOrNumber() == true || character == QLatin1Char('_');
}

int64 GetPowerOfTen(int32 exponent)
{
    int64 value = 1;
    for (int32 i = 0; i < exponent; ++i)
    {
        value *= DECIMAL_BASE;
    }
    return value;
}

bool IsPunctuation(const Token& token, char character)
{
    return token.Kind == TokenKind::Punctuation && token.Punctuation == QLatin1Char(character);
}

/// Whether a sign written before the next token reads as a sign: after an operator or an
/// opening bracket, not after an operand (`x - 1`) or another additive operator.
bool CanTakeSign(const QList<Token>& tokens)
{
    if (tokens.isEmpty() == true)
    {
        return true;
    }
    const Token& last = tokens.constLast();
    return last.Kind == TokenKind::Punctuation && IsPunctuation(last, ')') == false &&
           IsPunctuation(last, ']') == false && IsPunctuation(last, '-') == false && IsPunctuation(last, '+') == false;
}

bool IsSuffixValid(QStringView suffix, bool hasPoint)
{
    for (const QChar character : suffix)
    {
        const QChar lower = character.toLower();
        const bool isFloatSuffix = lower == QLatin1Char('f') || lower == QLatin1Char('h') || lower == QLatin1Char('l');
        if (isFloatSuffix == false && (lower != QLatin1Char('u') || hasPoint == true))
        {
            return false;
        }
    }
    return true;
}

Token LexNumber(QStringView line, int32 start, bool hasSign, bool canTakeSign)
{
    const int32 count = static_cast<int32>(line.size());
    Token token;
    token.Kind = TokenKind::Number;
    token.Start = start;
    token.IsScrubbable = true;
    int32 i = start + (hasSign == true ? 1 : 0);
    if (line.at(i) == QLatin1Char('0') && i + 1 < count &&
        (line.at(i + 1) == QLatin1Char('x') || line.at(i + 1) == QLatin1Char('X')))
    {
        token.IsScrubbable = false;
        i += 2;
        while (i < count && IsIdentifierPart(line.at(i)) == true)
        {
            ++i;
        }
        token.End = i;
        return token;
    }
    CodeNumberLiteral& number = token.Number;
    int32 digits = 0;
    int64 units = 0;
    const auto readDigits = [&](bool isFraction) {
        while (i < count && IsDigit(line.at(i)) == true)
        {
            if (digits < MAX_LITERAL_DIGITS)
            {
                units = units * DECIMAL_BASE + (line.at(i).unicode() - u'0');
            }
            ++digits;
            number.Decimals += isFraction == true ? 1 : 0;
            ++i;
        }
    };
    readDigits(false);
    if (i < count && line.at(i) == QLatin1Char('.'))
    {
        number.HasPoint = true;
        ++i;
        readDigits(true);
    }
    if (i < count && (line.at(i) == QLatin1Char('e') || line.at(i) == QLatin1Char('E')))
    {
        // Exponents are not scrubbed: the step of the last digit is not visible in them.
        token.IsScrubbable = false;
        ++i;
        if (i < count && (line.at(i) == QLatin1Char('+') || line.at(i) == QLatin1Char('-')))
        {
            ++i;
        }
        while (i < count && IsDigit(line.at(i)) == true)
        {
            ++i;
        }
    }
    const int32 suffixStart = i;
    while (i < count && IsIdentifierPart(line.at(i)) == true)
    {
        ++i;
    }
    number.Suffix = line.mid(suffixStart, i - suffixStart).toString();
    if (digits > MAX_LITERAL_DIGITS || IsSuffixValid(number.Suffix, number.HasPoint) == false)
    {
        token.IsScrubbable = false;
    }
    number.IsUnsigned = number.Suffix.contains(QLatin1Char('u'), Qt::CaseInsensitive);
    number.Units = hasSign == true ? -units : units;
    number.CanBeNegative = hasSign == true || canTakeSign == true;
    number.Start = start;
    number.End = i;
    token.End = i;
    return token;
}

QList<Token> LexLine(QStringView line)
{
    QList<Token> tokens;
    const int32 count = static_cast<int32>(line.size());
    int32 i = 0;
    while (i < count)
    {
        const QChar character = line.at(i);
        const QChar next = i + 1 < count ? line.at(i + 1) : QChar();
        if (character.isSpace() == true)
        {
            ++i;
            continue;
        }
        if (character == QLatin1Char('/') && next == QLatin1Char('/'))
        {
            break;
        }
        if (character == QLatin1Char('/') && next == QLatin1Char('*'))
        {
            const qsizetype close = line.indexOf(QStringView(u"*/"), i + 2);
            if (close < 0)
            {
                break;
            }
            i = static_cast<int32>(close) + 2;
            continue;
        }
        if (character == QLatin1Char('"'))
        {
            ++i;
            while (i < count && line.at(i) != QLatin1Char('"'))
            {
                i += line.at(i) == QLatin1Char('\\') ? 2 : 1;
            }
            ++i;
            continue;
        }
        if (IsIdentifierStart(character) == true)
        {
            Token token;
            token.Kind = TokenKind::Identifier;
            token.Start = i;
            while (i < count && IsIdentifierPart(line.at(i)) == true)
            {
                ++i;
            }
            token.End = i;
            tokens.append(token);
            continue;
        }
        const bool isFractionStart = character == QLatin1Char('.') && IsDigit(next) == true;
        const bool isSign =
            character == QLatin1Char('-') && CanTakeSign(tokens) == true &&
            (IsDigit(next) == true || (next == QLatin1Char('.') && i + 2 < count && IsDigit(line.at(i + 2)) == true));
        if (IsDigit(character) == true || isFractionStart == true || isSign == true)
        {
            const Token token = LexNumber(line, i, isSign, CanTakeSign(tokens));
            i = token.End;
            tokens.append(token);
            continue;
        }
        Token token;
        token.Start = i;
        token.End = i + 1;
        token.Punctuation = character;
        tokens.append(token);
        ++i;
    }
    return tokens;
}

int32 GetColorComponentCount(QStringView name)
{
    for (const QStringView type : COLOR_TYPES)
    {
        if (name == type)
        {
            return type.back().unicode() - u'0';
        }
    }
    return 0;
}

int32 GetColorAliasComponentCount(QStringView name)
{
    for (usize i = 0; i < COLOR_ALIAS_COUNT; ++i)
    {
        if (name == COLOR_ALIASES[i])
        {
            return COLOR_ALIAS_COMPONENTS[i];
        }
    }
    return 0;
}

bool IsColorName(QStringView name)
{
    return name.endsWith(QStringView(u"color"), Qt::CaseInsensitive) == true ||
           name.endsWith(QStringView(u"colour"), Qt::CaseInsensitive) == true;
}

QStringView GetTokenText(QStringView line, const Token& token)
{
    return line.mid(token.Start, token.End - token.Start);
}

/// Whether the declaration whose name is token `name` declares a color: its type is a Slang color
/// alias (`ColorRgb name`) or a vector tagged with the LUSL color space (`float32x3<LinearRgb> name`).
bool IsColorDeclaration(QStringView line, const QList<Token>& tokens, qsizetype name)
{
    if (name >= 1 && tokens.at(name - 1).Kind == TokenKind::Identifier &&
        GetColorAliasComponentCount(GetTokenText(line, tokens.at(name - 1))) != 0)
    {
        return true;
    }
    // The tokens before the name: vector `<` space `>`.
    constexpr qsizetype CLOSE_BEFORE_NAME = 1;
    constexpr qsizetype SPACE_BEFORE_NAME = 2;
    constexpr qsizetype OPEN_BEFORE_NAME = 3;
    constexpr qsizetype VECTOR_BEFORE_NAME = 4;
    if (name < VECTOR_BEFORE_NAME)
    {
        return false;
    }
    const Token& vector = tokens.at(name - VECTOR_BEFORE_NAME);
    const Token& space = tokens.at(name - SPACE_BEFORE_NAME);
    return vector.Kind == TokenKind::Identifier && GetColorComponentCount(GetTokenText(line, vector)) != 0 &&
           IsPunctuation(tokens.at(name - OPEN_BEFORE_NAME), '<') == true && space.Kind == TokenKind::Identifier &&
           GetTokenText(line, space) == COLOR_SPACE && IsPunctuation(tokens.at(name - CLOSE_BEFORE_NAME), '>') == true;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): units, then their decimals, as CodeNumberLiteral stores them.
QString FormatNumber(int64 units, int32 decimals, bool hasPoint, const QString& suffix)
{
    QString text;
    if (units < 0)
    {
        text.append(QLatin1Char('-'));
    }
    const int64 magnitude = units < 0 ? -units : units;
    const int64 scale = GetPowerOfTen(decimals);
    text.append(QString::number(magnitude / scale));
    if (hasPoint == true)
    {
        text.append(QLatin1Char('.'));
        if (decimals > 0)
        {
            text.append(QString::number(magnitude % scale).rightJustified(decimals, QLatin1Char('0')));
        }
    }
    return text + suffix;
}

QString FormatPickedComponent(float64 value, const CodeNumberLiteral& component)
{
    int64 units = qRound64(value * static_cast<float64>(GetPowerOfTen(PICKED_DECIMALS)));
    int32 decimals = PICKED_DECIMALS;
    while (decimals > 1 && units % DECIMAL_BASE == 0)
    {
        units /= DECIMAL_BASE;
        --decimals;
    }
    // An integer literal's suffix ("1u") does not fit a fraction; a float suffix stays.
    const bool isFloatSuffix = IsSuffixValid(component.Suffix, true) == true;
    return FormatNumber(units, decimals, true, isFloatSuffix == true ? component.Suffix : QString());
}
} // namespace

bool FindCodeNumberLiteral(QStringView line, int32 column, CodeNumberLiteral& outLiteral)
{
    for (const Token& token : LexLine(line))
    {
        if (token.Kind == TokenKind::Number && token.IsScrubbable == true && token.Start <= column &&
            column <= token.End)
        {
            outLiteral = token.Number;
            return true;
        }
    }
    return false;
}

QList<CodeColorLiteral> FindCodeColorLiterals(QStringView line)
{
    QList<CodeColorLiteral> colors;
    const QList<Token> tokens = LexLine(line);
    const qsizetype count = tokens.size();
    // A color alias constructor is a color anywhere. A vector constructor is one when it is
    // assigned (`name =` before it) to a color declaration or to a name ending in Color/Colour.
    constexpr qsizetype NAME_AND_ASSIGNMENT = 2;
    for (qsizetype k = 0; k + 1 < count; ++k)
    {
        const Token& type = tokens.at(k);
        if (type.Kind != TokenKind::Identifier || IsPunctuation(tokens.at(k + 1), '(') == false)
        {
            continue;
        }
        int32 components = GetColorAliasComponentCount(GetTokenText(line, type));
        if (components == 0 && k >= NAME_AND_ASSIGNMENT && IsPunctuation(tokens.at(k - 1), '=') == true &&
            tokens.at(k - 2).Kind == TokenKind::Identifier &&
            (IsColorName(GetTokenText(line, tokens.at(k - 2))) == true ||
             IsColorDeclaration(line, tokens, k - 2) == true))
        {
            components = GetColorComponentCount(GetTokenText(line, type));
        }
        if (components == 0)
        {
            continue;
        }
        CodeColorLiteral color;
        color.Start = type.Start;
        color.ComponentCount = components;
        qsizetype m = k + 2;
        bool isValid = true;
        for (int32 c = 0; c < components && isValid == true; ++c)
        {
            const char separator = c + 1 < components ? ',' : ')';
            isValid = m + 1 < count && tokens.at(m).Kind == TokenKind::Number && tokens.at(m).IsScrubbable == true &&
                      IsPunctuation(tokens.at(m + 1), separator) == true;
            if (isValid == true)
            {
                color.Components[static_cast<usize>(c)] = tokens.at(m).Number;
                color.End = tokens.at(m + 1).End;
                m += 2;
            }
        }
        if (isValid == true)
        {
            colors.append(color);
        }
    }
    return colors;
}

QString ComputeScrubbedCodeNumber(const CodeNumberLiteral& literal, int32 deltaPixels, Qt::KeyboardModifiers modifiers)
{
    int64 units = literal.Units;
    int32 decimals = literal.Decimals;
    if (modifiers.testFlag(Qt::ShiftModifier) == true && literal.HasPoint == true && decimals < MAX_LITERAL_DIGITS)
    {
        units *= DECIMAL_BASE;
        ++decimals;
    }
    const int64 step = modifiers.testFlag(Qt::ControlModifier) == true ? COARSE_STEP_UNITS : 1;
    units += static_cast<int64>(deltaPixels / CODE_SCRUB_PIXELS_PER_STEP) * step;
    const int64 limit = GetPowerOfTen(MAX_LITERAL_DIGITS) - 1;
    const int64 minimum = literal.CanBeNegative == true && literal.IsUnsigned == false ? -limit : 0;
    units = math::Clamp(units, minimum, limit);
    return FormatNumber(units, decimals, literal.HasPoint, literal.Suffix);
}

float64 GetCodeNumberValue(const CodeNumberLiteral& literal)
{
    return static_cast<float64>(literal.Units) / static_cast<float64>(GetPowerOfTen(literal.Decimals));
}

float64 GetCodeColorIntensity(const CodeColorLiteral& color)
{
    float64 intensity = 1;
    for (usize i = 0; i < ALPHA_COMPONENT; ++i)
    {
        intensity = math::Max(intensity, GetCodeNumberValue(color.Components[i]));
    }
    return intensity;
}

QColor GetCodeColorDisplay(const CodeColorLiteral& color, float64 intensity)
{
    StaticArray<float32, MAX_CODE_COLOR_COMPONENTS> channels = {0.0F, 0.0F, 0.0F, 1.0F};
    for (usize i = 0; i < static_cast<usize>(color.ComponentCount); ++i)
    {
        const float64 value = GetCodeNumberValue(color.Components[i]) / (i < ALPHA_COMPONENT ? intensity : 1.0);
        const float32 clamped = static_cast<float32>(math::Clamp(value, 0.0, 1.0));
        channels[i] = i < ALPHA_COMPONENT ? math::EncodeSrgb(clamped) : clamped;
    }
    return QColor::fromRgbF(channels[0], channels[1], channels[2], channels[ALPHA_COMPONENT]);
}

QString
FormatCodeColorLiteral(QStringView line, const CodeColorLiteral& color, const QColor& display, float64 intensity)
{
    const QColor rgb = display.toRgb();
    const StaticArray<float64, MAX_CODE_COLOR_COMPONENTS> values = {
        static_cast<float64>(math::DecodeSrgb(rgb.redF())) * intensity,
        static_cast<float64>(math::DecodeSrgb(rgb.greenF())) * intensity,
        static_cast<float64>(math::DecodeSrgb(rgb.blueF())) * intensity,
        static_cast<float64>(rgb.alphaF()),
    };
    QString text = line.mid(color.Start, color.End - color.Start).toString();
    for (int32 c = color.ComponentCount - 1; c >= 0; --c)
    {
        const CodeNumberLiteral& component = color.Components[static_cast<usize>(c)];
        text.replace(component.Start - color.Start,
                     component.End - component.Start,
                     FormatPickedComponent(values[static_cast<usize>(c)], component));
    }
    return text;
}
} // namespace ludus::editor
