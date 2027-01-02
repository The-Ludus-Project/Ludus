#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <span>
#include <string_view>

namespace ludus::content::sequence_content::internal
{
namespace parsing = foundation::parsing;
using foundation::uint64;
using foundation::usize;

/// Deepest writer nesting; the deepest source document plus inline value arrays.
inline constexpr usize MAX_WRITER_DEPTH = 8;

/// Canonical JSON: two-space indentation and one member or element per line,
/// except inline containers (numeric vectors and keys), which stay on one line.
class SourceWriter final
{
public:
    explicit SourceWriter(std::span<foundation::uint8> scratch) noexcept : mWriter(scratch) {}

    void Open(char bracket, bool isInline = false) noexcept
    {
        mWriter.Raw({&bracket, 1});
        ++mDepth;
        LUDUS_ASSERT(mDepth < MAX_WRITER_DEPTH);
        mIsFirst[mDepth] = true;
        mIsInline[mDepth] = isInline == true || mIsInline[mDepth - 1] == true;
    }
    void Close(char bracket) noexcept
    {
        const bool isInline = mIsInline[mDepth];
        const bool isEmpty = mIsFirst[mDepth];
        --mDepth;
        if (isInline == false && isEmpty == false)
        {
            newline();
        }
        mWriter.Raw({&bracket, 1});
    }
    void Member(std::string_view key) noexcept
    {
        separate();
        mWriter.String(key);
        mWriter.Raw(": ");
    }
    void Element() noexcept
    {
        separate();
    }
    void String(std::string_view value) noexcept
    {
        mWriter.String(value);
    }
    /// Write one complete JSON value produced by another canonical writer.
    void Raw(std::string_view json) noexcept
    {
        mWriter.Raw(json);
    }
    void Integer(uint64 value) noexcept
    {
        mWriter.Integer(value);
    }
    void Number(foundation::float64 value) noexcept
    {
        mWriter.Number(value);
    }
    void Boolean(bool isTrue) noexcept
    {
        mWriter.Boolean(isTrue);
    }
    [[nodiscard]] parsing::ParseStatus Finish(std::span<const foundation::uint8>& outText) noexcept
    {
        return mWriter.Finish(outText);
    }

private:
    void separate() noexcept
    {
        if (mIsFirst[mDepth] == false)
        {
            mWriter.Raw(",");
            if (mIsInline[mDepth] == true)
            {
                mWriter.Raw(" ");
            }
        }
        mIsFirst[mDepth] = false;
        if (mIsInline[mDepth] == false)
        {
            newline();
        }
    }
    void newline() noexcept
    {
        mWriter.Raw("\n");
        for (usize level = 0; level < mDepth; ++level)
        {
            mWriter.Raw("  ");
        }
    }

    parsing::JsonWriter mWriter;
    usize mDepth = 0;
    foundation::StaticArray<bool, MAX_WRITER_DEPTH> mIsFirst{};
    foundation::StaticArray<bool, MAX_WRITER_DEPTH> mIsInline{};
};
} // namespace ludus::content::sequence_content::internal
