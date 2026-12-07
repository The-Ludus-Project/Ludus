#include "internal/code_json_strings.h"

namespace ludus::editor
{
using foundation::int32;

namespace
{
constexpr int32 HEX_DIGIT_COUNT = 4;
constexpr int32 HEX_BASE = 16;
/// Characters below this are control characters a JSON string must escape (RFC 8259 §7).
constexpr char16_t FIRST_UNESCAPED = u' ';

/// One open object or array, as the scan descends.
struct Container final
{
    QString Pointer;
    QString Key;
    int32 Index = 0;
    bool IsObject = false;
    bool IsExpectingKey = false;
    bool HasKey = false;
};

[[nodiscard]] QString EscapePointerSegment(const QString& segment)
{
    QString escaped = segment;
    escaped.replace(QLatin1Char('~'), QStringLiteral("~0"));
    escaped.replace(QLatin1Char('/'), QStringLiteral("~1"));
    return escaped;
}

/// The pointer of a value that starts now, inside `containers`.
[[nodiscard]] QString GetValuePointer(const QList<Container>& containers)
{
    if (containers.isEmpty() == true)
    {
        return {};
    }
    const Container& container = containers.constLast();
    if (container.IsObject == true)
    {
        return container.Pointer + QLatin1Char('/') +
               EscapePointerSegment(container.HasKey == true ? container.Key : QString());
    }
    return container.Pointer + QLatin1Char('/') + QString::number(container.Index);
}

[[nodiscard]] bool IsLineEnd(QChar character) noexcept
{
    return character == QLatin1Char('\n') || character == QLatin1Char('\r');
}

/// The value of the four hexadecimal digits at `start`, or -1.
[[nodiscard]] int32 ReadHexUnit(QStringView text, int32 start) noexcept
{
    if (start + HEX_DIGIT_COUNT > text.size())
    {
        return -1;
    }
    bool isOk = false;
    const int32 unit = text.sliced(start, HEX_DIGIT_COUNT).toInt(&isOk, HEX_BASE);
    return isOk == true ? unit : -1;
}

/// Read the string whose opening quote is at `quote`. Returns the index after it.
int32 ReadString(QStringView text, int32 quote, CodeJsonString& outString)
{
    const int32 size = static_cast<int32>(text.size());
    int32 index = quote + 1;
    outString.Start = index;
    outString.IsTerminated = false;
    outString.Value.clear();
    while (index < size && IsLineEnd(text.at(index)) == false)
    {
        const QChar character = text.at(index);
        if (character == QLatin1Char('"'))
        {
            outString.End = index;
            outString.IsTerminated = true;
            return index + 1;
        }
        if (character != QLatin1Char('\\') || index + 1 >= size || IsLineEnd(text.at(index + 1)) == true)
        {
            outString.Value += character;
            ++index;
            continue;
        }
        const QChar escape = text.at(index + 1);
        switch (escape.unicode())
        {
            case u'"':
            case u'\\':
            case u'/':
                outString.Value += escape;
                break;
            case u'b':
                outString.Value += QChar(u'\b');
                break;
            case u'f':
                outString.Value += QChar(u'\f');
                break;
            case u'n':
                outString.Value += QChar(u'\n');
                break;
            case u'r':
                outString.Value += QChar(u'\r');
                break;
            case u't':
                outString.Value += QChar(u'\t');
                break;
            case u'u': {
                const int32 unit = ReadHexUnit(text, index + 2);
                if (unit < 0)
                {
                    outString.Value += text.sliced(index, 2);
                    break;
                }
                outString.Value += QChar(static_cast<char16_t>(unit));
                index += HEX_DIGIT_COUNT;
                break;
            }
            default:
                outString.Value += text.sliced(index, 2);
                break;
        }
        index += 2;
    }
    outString.End = index;
    return index;
}
} // namespace

QList<CodeJsonString> FindCodeJsonStrings(QStringView text)
{
    QList<CodeJsonString> strings;
    QList<Container> containers;
    // Containers opened past the depth limit, whose contents are skipped.
    int32 skippedDepth = 0;
    const int32 size = static_cast<int32>(text.size());
    int32 index = 0;
    while (index < size)
    {
        const QChar character = text.at(index);
        if (character == QLatin1Char('"'))
        {
            CodeJsonString string;
            index = ReadString(text, index, string);
            if (skippedDepth > 0)
            {
                continue;
            }
            if (containers.isEmpty() == false && containers.constLast().IsObject == true &&
                containers.constLast().IsExpectingKey == true)
            {
                Container& container = containers.last();
                container.Key = string.Value;
                container.HasKey = true;
                container.IsExpectingKey = false;
                continue;
            }
            string.Pointer = GetValuePointer(containers);
            strings.append(string);
            continue;
        }
        if (character == QLatin1Char('{') || character == QLatin1Char('['))
        {
            if (skippedDepth > 0 || containers.size() >= CODE_JSON_MAX_DEPTH)
            {
                ++skippedDepth;
            }
            else
            {
                Container container;
                container.Pointer = GetValuePointer(containers);
                container.IsObject = character == QLatin1Char('{');
                container.IsExpectingKey = container.IsObject;
                containers.append(container);
            }
        }
        else if (character == QLatin1Char('}') || character == QLatin1Char(']'))
        {
            if (skippedDepth > 0)
            {
                --skippedDepth;
            }
            else if (containers.isEmpty() == false)
            {
                containers.removeLast();
            }
        }
        else if (character == QLatin1Char(',') && skippedDepth == 0 && containers.isEmpty() == false)
        {
            Container& container = containers.last();
            if (container.IsObject == true)
            {
                container.IsExpectingKey = true;
                container.HasKey = false;
            }
            else
            {
                ++container.Index;
            }
        }
        else if (character == QLatin1Char(':') && skippedDepth == 0 && containers.isEmpty() == false)
        {
            containers.last().IsExpectingKey = false;
        }
        ++index;
    }
    return strings;
}

QString GetCodeJsonParentPointer(const QString& pointer)
{
    const qsizetype slash = pointer.lastIndexOf(QLatin1Char('/'));
    return slash <= 0 ? QString() : pointer.left(slash);
}

bool IsCodeJsonPointerMatch(QStringView pointer, QStringView pattern)
{
    const QList<QStringView> segments = pointer.split(QLatin1Char('/'));
    const QList<QStringView> expected = pattern.split(QLatin1Char('/'));
    if (segments.size() != expected.size())
    {
        return false;
    }
    for (qsizetype index = 0; index < segments.size(); ++index)
    {
        if (expected.at(index) != QStringView(u"*") && expected.at(index) != segments.at(index))
        {
            return false;
        }
    }
    return true;
}

QString EscapeCodeJsonString(const QString& value)
{
    QString escaped;
    escaped.reserve(value.size());
    for (const QChar character : value)
    {
        switch (character.unicode())
        {
            case u'"':
                escaped += QStringLiteral("\\\"");
                break;
            case u'\\':
                escaped += QStringLiteral("\\\\");
                break;
            case u'\n':
                escaped += QStringLiteral("\\n");
                break;
            case u'\r':
                escaped += QStringLiteral("\\r");
                break;
            case u'\t':
                escaped += QStringLiteral("\\t");
                break;
            default:
                if (character.unicode() < FIRST_UNESCAPED)
                {
                    escaped += QStringLiteral("\\u%1").arg(static_cast<int32>(character.unicode()),
                                                           HEX_DIGIT_COUNT,
                                                           HEX_BASE,
                                                           QLatin1Char('0'));
                }
                else
                {
                    escaped += character;
                }
                break;
        }
    }
    return escaped;
}
} // namespace ludus::editor
