// Closed YAML profile for shader options. No tags, anchors, aliases, merge keys or external includes.
#include "internal/format_style.hpp"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/strings/utf8.hpp>

namespace ludus::tooling::shader_language::internal
{
namespace
{
constexpr usize MAX_DEPTH = 8;
constexpr usize MAX_SECTIONS = 32;

[[nodiscard]] std::string_view Trim(std::string_view text) noexcept
{
    while (text.starts_with(' ') == true)
    {
        text.remove_prefix(1);
    }
    while (text.ends_with(' ') == true)
    {
        text.remove_suffix(1);
    }
    return text;
}

// Skip quoted markers and nested flow mappings.
[[nodiscard]] usize FindDelimiter(std::string_view text, char delimiter) noexcept
{
    char quote = 0;
    usize depth = 0;
    for (usize i = 0; i < text.size(); ++i)
    {
        const char c = text[i];
        if (quote != 0)
        {
            if (c == quote)
            {
                quote = 0;
            }
        }
        else if (c == '"' || c == '\'')
        {
            quote = c;
        }
        else if (c == delimiter && depth == 0 && (c != '#' || i == 0 || text[i - 1] == ' '))
        {
            return i;
        }
        else if (c == '{' || c == '[')
        {
            ++depth;
        }
        else if ((c == '}' || c == ']') && depth > 0)
        {
            --depth;
        }
    }
    return text.size();
}

[[nodiscard]] bool ReadScalar(std::string_view text, StyleText& outValue) noexcept
{
    if (text.empty() == true)
    {
        return false;
    }
    if (text.front() == '"' || text.front() == '\'')
    {
        if (text.size() < 2 || text.back() != text.front() || text.find(text.front(), 1) != text.size() - 1 ||
            (text.front() == '"' && text.find('\\') != std::string_view::npos))
        {
            return false;
        }
        text = text.substr(1, text.size() - 2);
    }
    else if (text.find_first_of("[]{}!&*|>\"',:%@") != std::string_view::npos || text.starts_with("- ") == true ||
             text.starts_with("? ") == true)
    {
        return false;
    }
    return text.empty() == false && outValue.TryAssign(text) == StringStatus::Ok;
}

[[nodiscard]] bool AppendItem(std::string_view text, StyleText& inoutList) noexcept
{
    StyleText item;
    if (ReadScalar(Trim(text), item) == false || item.GetView().find_first_of("[],") != std::string_view::npos)
    {
        return false;
    }
    if (inoutList.IsEmpty() == true)
    {
        (void)inoutList.TryAssign("[");
    }
    else
    {
        (void)inoutList.TryErase(inoutList.GetSize() - 1, 1);
        if (inoutList.TryAppend(", ") != StringStatus::Ok)
        {
            return false;
        }
    }
    return inoutList.TryAppend(item.GetView()) == StringStatus::Ok && inoutList.TryAppend("]") == StringStatus::Ok;
}

[[nodiscard]] bool ReadList(std::string_view text, StyleText& outValue) noexcept
{
    if (text.ends_with(']') == false)
    {
        return false;
    }
    text = Trim(text.substr(1, text.size() - 2));
    if (text.empty() == true)
    {
        return outValue.TryAssign("[]") == StringStatus::Ok;
    }
    while (text.empty() == false)
    {
        const usize comma = FindDelimiter(text, ',');
        if (AppendItem(text.substr(0, comma), outValue) == false)
        {
            return false;
        }
        if (comma == text.size())
        {
            break;
        }
        text = Trim(text.substr(comma + 1));
    }
    return true;
}

struct Level final
{
    usize Indent = 0;
    bool IsList = false;
    StaticString<MAX_STYLE_KEY_BYTES> Prefix;
};

class MappingReader final
{
public:
    MappingReader(StyleLayer& inoutLayer, FormatStyle& inoutStyle) noexcept : mLayer(inoutLayer), mStyle(inoutStyle) {}

    [[nodiscard]] Status Read(std::string_view text) noexcept
    {
        mStart = text.data();
        mLocation.Path = mLayer.Base.Path;
        Utf8View validated;
        usize offset = 0;
        if (ValidateUtf8(text, validated, offset) != StringStatus::Ok)
        {
            mLocation.Line = 1;
            for (usize i = 0; i < offset; ++i)
            {
                if (text[i] == '\n')
                {
                    ++mLocation.Line;
                }
            }
            return RejectStyle(mStyle, mLocation, "Save the configuration as UTF-8.");
        }
        constexpr std::string_view BOM = "\xEF\xBB\xBF";
        if (text.starts_with(BOM) == true)
        {
            text.remove_prefix(BOM.size());
        }
        while (text.empty() == false)
        {
            ++mLocation.Line;
            const usize end = text.find('\n');
            std::string_view line = text.substr(0, end);
            text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
            if (line.ends_with('\r') == true)
            {
                line.remove_suffix(1);
            }
            for (const char c : line)
            {
                if (static_cast<uint8>(c) < static_cast<uint8>(' '))
                {
                    return reject();
                }
            }
            line = line.substr(0, FindDelimiter(line, '#'));
            const usize indent = line.find_first_not_of(' ');
            if (indent == std::string_view::npos)
            {
                continue;
            }
            const Status status = readLine(indent, Trim(line));
            if (status != Status::Ready)
            {
                return status;
            }
        }
        if (mIsChildRequired == true || mHasDocument == false)
        {
            return reject();
        }
        return selectSections();
    }

private:
    const char* mStart;
    StyleLayer& mLayer;
    FormatStyle& mStyle;
    StyleProperty mLocation;
    StaticArray<Level, MAX_DEPTH> mLevels{};
    usize mDepth = 0;
    usize mSection = 1;
    bool mIsChildRequired = false;
    bool mHasDocument = false;
    bool mHasMarker = false;
    bool mIsClosed = false;
    bool mIsFlow = false;

    [[nodiscard]] Status reject() noexcept
    {
        if (mLocation.Line == 0)
        {
            mLocation.Line = 1;
        }
        return RejectStyle(
            mStyle,
            mLocation,
            "Use a UTF-8 YAML mapping with spaces and simple values. Remove tags, aliases and merge keys.");
    }

    [[nodiscard]] Status readLine(usize indent, std::string_view line) noexcept
    {
        if (indent == 0 && (line == "---" || line.starts_with("--- ") == true))
        {
            if (mIsChildRequired == true || (mHasMarker == true && mHasDocument == false))
            {
                return reject();
            }
            if (mHasDocument == true && (mLayer.IsClang == false || ++mSection > MAX_SECTIONS))
            {
                return reject();
            }
            mHasMarker = true;
            mHasDocument = false;
            mIsClosed = false;
            mIsFlow = false;
            mDepth = 0;
            line = Trim(line.substr(std::string_view("---").size()));
            if (line.empty() == true)
            {
                return Status::Ready;
            }
        }
        if (mIsClosed == true)
        {
            return reject();
        }
        if (indent == 0 && line == "...")
        {
            mIsClosed = true;
            return mHasDocument == true && mIsChildRequired == false ? Status::Ready : reject();
        }
        if (mIsFlow == true)
        {
            return reject();
        }
        if (mHasDocument == false && indent == 0 && line.starts_with('{') == true)
        {
            mHasDocument = true;
            mIsFlow = true;
            return readFlow(line, {}, 0);
        }
        mHasDocument = true;
        if (mIsChildRequired == true)
        {
            if (indent <= mLevels[mDepth].Indent || mDepth + 1 >= MAX_DEPTH)
            {
                return reject();
            }
            ++mDepth;
            mLevels[mDepth].Indent = indent;
            StyleEntry& container = mLayer.Entries.GetLast();
            container.IsList = line.starts_with("- ");
            container.IsMap = container.IsList == false;
            mLevels[mDepth].IsList = container.IsList;
            mLevels[mDepth].Prefix = container.Property.Key;
            mIsChildRequired = false;
        }
        while (mDepth > 0 && indent < mLevels[mDepth].Indent)
        {
            --mDepth;
        }
        if (indent != mLevels[mDepth].Indent)
        {
            return reject();
        }
        if (mLevels[mDepth].IsList == true)
        {
            if (line.starts_with("- ") == false ||
                AppendItem(line.substr(2), mLayer.Entries.GetLast().Property.Value) == false)
            {
                return reject();
            }
            if (mLayer.BindingsOrNull != nullptr)
            {
                mLayer.BindingsOrNull->GetLast().End = static_cast<usize>(line.data() - mStart) + line.size();
            }
            return Status::Ready;
        }
        return readPair(line, mLevels[mDepth].Prefix.GetView(), mDepth, false);
    }

    [[nodiscard]] Status readFlow(std::string_view text, std::string_view prefix, usize depth) noexcept
    {
        if (depth >= MAX_DEPTH || text.ends_with('}') == false)
        {
            return reject();
        }
        const std::string_view mapping = text;
        text = Trim(text.substr(1, text.size() - 2));
        if (depth == 0 && text.empty() == true && mLayer.BindingsOrNull != nullptr)
        {
            // An empty root has no first key to anchor an insertion. Record the space inside its braces.
            const usize start = static_cast<usize>(mapping.data() - mStart);
            const StyleBinding root =
            {
                .Key = {},
                .Start = start,
                .Value = start + 1,
                .End = start + mapping.size(),
                .IsFlow = true,
            };
            if (mLayer.BindingsOrNull->TryAdd(root) == false)
            {
                return Status::OutOfMemory;
            }
        }
        while (text.empty() == false)
        {
            const usize comma = FindDelimiter(text, ',');
            const Status status = readPair(Trim(text.substr(0, comma)), prefix, depth, true);
            if (status != Status::Ready || comma == text.size())
            {
                return status;
            }
            text = Trim(text.substr(comma + 1));
        }
        return Status::Ready;
    }

    [[nodiscard]] Status readPair(std::string_view pair, std::string_view prefix, usize depth, bool isFlow) noexcept
    {
        const usize separator = pair.find(':');
        if (separator == std::string_view::npos || (separator + 1 < pair.size() && pair[separator + 1] != ' '))
        {
            return reject();
        }
        StyleText key;
        if (ReadScalar(Trim(pair.substr(0, separator)), key) == false ||
            key.GetView().find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") !=
                std::string_view::npos ||
            mLocation.Key.TryAssign(prefix) != StringStatus::Ok ||
            (prefix.empty() == false && mLocation.Key.TryAppend(".") != StringStatus::Ok) ||
            mLocation.Key.TryAppend(key.GetView()) != StringStatus::Ok)
        {
            return reject();
        }
        for (const StyleEntry& other : mLayer.Entries)
        {
            if (other.Section == mSection && other.Property.Key.GetView() == mLocation.Key.GetView())
            {
                return RejectStyle(mStyle, mLocation, "Remove the duplicate property from this mapping.");
            }
        }
        if (mLayer.Entries.GetSize() >= MAX_STYLE_ENTRIES)
        {
            return RejectStyle(mStyle, mLocation, "Reduce the number of configuration entries.");
        }
        const std::string_view value = Trim(pair.substr(separator + 1));
        StyleEntry entry;
        entry.Property = mLocation;
        entry.Section = mSection;
        entry.IsMap = value.empty() == true || value.starts_with('{') == true;
        entry.IsList = value.starts_with('[');
        if (entry.IsMap == false && (entry.IsList == true ? ReadList(value, entry.Property.Value)
                                                          : ReadScalar(value, entry.Property.Value)) == false)
        {
            return reject();
        }
        if (mLayer.BindingsOrNull != nullptr)
        {
            const StyleBinding binding =
            {
                .Key = entry.Property.Key,
                .Start = static_cast<usize>(pair.data() - mStart),
                .Value = static_cast<usize>(value.data() - mStart),
                .End = static_cast<usize>(pair.data() - mStart) + pair.size(),
                .IsFlow = isFlow,
            };
            if (mLayer.BindingsOrNull->TryAdd(binding) == false)
            {
                return Status::OutOfMemory;
            }
        }
        if (mLayer.Entries.TryAdd(entry) == false)
        {
            return Status::OutOfMemory;
        }
        if (value.empty() == true)
        {
            mIsChildRequired = true;
            return isFlow == true ? reject() : Status::Ready;
        }
        return entry.IsMap == true ? readFlow(value, entry.Property.Key.GetView(), depth + 1) : Status::Ready;
    }

    [[nodiscard]] Status selectSections() noexcept
    {
        for (usize section = 1; section <= mSection; ++section)
        {
            const StyleProperty* languageOrNull = nullptr;
            for (const StyleEntry& entry : mLayer.Entries)
            {
                if (entry.Section == section && entry.Property.Key.GetView() == "Language" && mLayer.IsClang == true)
                {
                    languageOrNull = &entry.Property;
                }
            }
            if (languageOrNull == nullptr)
            {
                if (section != 1)
                {
                    return RejectStyle(mStyle, mLocation, "Specify Language in each subsequent document.");
                }
                mLayer.CommonSection = section;
            }
            else if (languageOrNull->Value.GetView() == "Cpp")
            {
                if (mLayer.CppSection != 0)
                {
                    return RejectStyle(mStyle, *languageOrNull, "Combine duplicate C++ sections into one.");
                }
                mLayer.CppSection = section;
            }
            else if (languageOrNull->Value.IsEmpty() == true)
            {
                return RejectStyle(mStyle, *languageOrNull, "Specify a scalar Language such as Cpp.");
            }
        }
        for (const StyleEntry& entry : mLayer.Entries)
        {
            if ((entry.Section == mLayer.CommonSection || entry.Section == mLayer.CppSection) &&
                entry.Property.Key.GetView() == "BasedOnStyle")
            {
                if (entry.IsMap == true || entry.IsList == true)
                {
                    return RejectStyle(mStyle, entry.Property, "Choose a single preset name.");
                }
                mLayer.Base = entry.Property;
            }
        }
        return Status::Ready;
    }
};
} // namespace

Status ReadStyleMapping(std::string_view text, StyleLayer& inoutLayer, FormatStyle& inoutStyle) noexcept
{
    MappingReader reader(inoutLayer, inoutStyle);
    return reader.Read(text);
}
} // namespace ludus::tooling::shader_language::internal
