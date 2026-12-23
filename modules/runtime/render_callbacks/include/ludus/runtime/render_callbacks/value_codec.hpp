#pragma once

// Packed typed values shared by the generated callback views, the worker protocol and the host.
// Scalars are little-endian without padding. Boolean is one byte, 0 or 1. An array is a uint32 active
// count followed by its full capacity with zeroed unused elements, so equal values have equal bytes.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/byte_order.hpp>

#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/foundation/math/scalar.hpp>

#include <ludus/runtime/render_variables/storage.hpp>

#include <bit>
#include <type_traits>

namespace ludus::runtime::render_callbacks
{
using foundation::BorrowedView;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

/// @cond INTERNAL
namespace detail
{
template <usize Bytes>
struct Word;
template <>
struct Word<sizeof(foundation::uint8)>
{
    using Type = foundation::uint8;
};
template <>
struct Word<sizeof(foundation::uint16)>
{
    using Type = foundation::uint16;
};
template <>
struct Word<sizeof(foundation::uint32)>
{
    using Type = foundation::uint32;
};
template <>
struct Word<sizeof(foundation::uint64)>
{
    using Type = foundation::uint64;
};
} // namespace detail
/// @endcond

/// Decodes one value sequence in declared order. Any malformed value fails every later read.
class ValueReader final
{
public:
    /// Borrow packed bytes for the reader's lifetime.
    explicit ValueReader(BorrowedView<const uint8> bytes) noexcept : mBytes(bytes) {}

    /// Decode a scalar. Rejects truncation, a Boolean other than 0 or 1 and nonfinite numbers.
    template <typename Scalar>
        requires std::is_arithmetic_v<Scalar>
    [[nodiscard]] bool Transfer(Scalar& outValue) noexcept
    {
        typename detail::Word<sizeof(Scalar)>::Type word{};
        if (mHasFailed == true || mBytes.IsValid() == false || mBytes.GetSize() - mOffset < sizeof(Scalar) ||
            foundation::TryReadLittleEndian(remaining(), word) == false)
        {
            return fail();
        }
        if constexpr (std::is_same_v<Scalar, bool>)
        {
            if (word > 1)
            {
                return fail();
            }
            outValue = word == 1;
        }
        else
        {
            const Scalar value = std::bit_cast<Scalar>(word);
            if constexpr (std::is_floating_point_v<Scalar>)
            {
                if (foundation::math::IsFinite(value) == false)
                {
                    return fail();
                }
            }
            outValue = value;
        }
        mOffset += sizeof(Scalar);
        return true;
    }

    /// Decode a vector.
    template <typename Element, usize Length>
    [[nodiscard]] bool Transfer(foundation::StaticArray<Element, Length>& outValue) noexcept
    {
        for (Element& element : outValue)
        {
            if (Transfer(element) == false)
            {
                return false;
            }
        }
        return true;
    }

    /// Decode a bounded array. Rejects a count above its capacity.
    template <typename Element, usize Capacity>
    [[nodiscard]] bool Transfer(variables::Sequence<Element, Capacity>& outValue) noexcept
    {
        if (Transfer(outValue.Count) == false || outValue.Count > Capacity)
        {
            return fail();
        }
        return Transfer(outValue.Elements);
    }

    /// Decode a generated record.
    template <typename Record>
        requires requires(Record& inoutRecord, ValueReader& inoutReader) { Record::Visit(inoutRecord, inoutReader); }
    [[nodiscard]] bool Transfer(Record& outValue) noexcept
    {
        return Record::Visit(outValue, *this);
    }

    /// Whether every byte was consumed without a failure.
    [[nodiscard]] LUDUS_INLINE bool IsComplete() const noexcept
    {
        return mHasFailed == false && mOffset == mBytes.GetSize();
    }

private:
    [[nodiscard]] LUDUS_INLINE BorrowedView<const uint8> remaining() const noexcept
    {
        return {mBytes.GetDataOrNull() + mOffset, mBytes.GetSize() - mOffset};
    }

    [[nodiscard]] LUDUS_INLINE bool fail() noexcept
    {
        mHasFailed = true;
        return false;
    }

    BorrowedView<const uint8> mBytes;
    usize mOffset = 0;
    bool mHasFailed = false;
};

/// Encodes one value sequence in declared order into caller storage.
class ValueWriter final
{
public:
    /// Borrow writable storage for the writer's lifetime.
    explicit ValueWriter(BorrowedView<uint8> bytes) noexcept : mBytes(bytes) {}

    /// Encode a scalar. Rejects insufficient storage and nonfinite numbers.
    template <typename Scalar>
        requires std::is_arithmetic_v<Scalar>
    [[nodiscard]] bool Transfer(const Scalar& value) noexcept
    {
        if constexpr (std::is_floating_point_v<Scalar>)
        {
            if (foundation::math::IsFinite(value) == false)
            {
                return fail();
            }
        }
        using WordType = typename detail::Word<sizeof(Scalar)>::Type;
        WordType word{};
        if constexpr (std::is_same_v<Scalar, bool>)
        {
            word = value == true ? 1 : 0;
        }
        else
        {
            word = std::bit_cast<WordType>(value);
        }
        if (mHasFailed == true || mBytes.IsValid() == false || mBytes.GetSize() - mOffset < sizeof(Scalar) ||
            foundation::TryWriteLittleEndian(word, {mBytes.GetDataOrNull() + mOffset, sizeof(Scalar)}) == false)
        {
            return fail();
        }
        mOffset += sizeof(Scalar);
        return true;
    }

    /// Encode a vector.
    template <typename Element, usize Length>
    [[nodiscard]] bool Transfer(const foundation::StaticArray<Element, Length>& value) noexcept
    {
        for (const Element& element : value)
        {
            if (Transfer(element) == false)
            {
                return false;
            }
        }
        return true;
    }

    /// Encode a bounded array. Rejects a count above its capacity and zeroes unused elements.
    template <typename Element, usize Capacity>
    [[nodiscard]] bool Transfer(const variables::Sequence<Element, Capacity>& value) noexcept
    {
        if (value.Count > Capacity || Transfer(value.Count) == false)
        {
            return fail();
        }
        const Element unused{};
        for (usize index = 0; index < Capacity; ++index)
        {
            if (Transfer(index < value.Count ? value.Elements[index] : unused) == false)
            {
                return false;
            }
        }
        return true;
    }

    /// Encode a generated record.
    template <typename Record>
        requires requires(const Record& record, ValueWriter& inoutWriter) { Record::Visit(record, inoutWriter); }
    [[nodiscard]] bool Transfer(const Record& value) noexcept
    {
        return Record::Visit(value, *this);
    }

    /// Whether the storage was filled exactly without a failure.
    [[nodiscard]] LUDUS_INLINE bool IsComplete() const noexcept
    {
        return mHasFailed == false && mOffset == mBytes.GetSize();
    }

private:
    [[nodiscard]] LUDUS_INLINE bool fail() noexcept
    {
        mHasFailed = true;
        return false;
    }

    BorrowedView<uint8> mBytes;
    usize mOffset = 0;
    bool mHasFailed = false;
};

/// Node kinds of a packed layout, stored in preorder. The tool writes the same numbers.
enum class LayoutKind : uint8
{
    Boolean, ///< One byte, 0 or 1.
    Int8,    ///< Signed byte.
    Int16,   ///< Two bytes.
    Int32,   ///< Four bytes.
    Int64,   ///< Eight bytes.
    UInt8,   ///< Unsigned byte.
    UInt16,  ///< Two bytes.
    UInt32,  ///< Four bytes.
    UInt64,  ///< Eight bytes.
    Float32, ///< Finite binary32.
    Float64, ///< Finite binary64.
    Vector,  ///< Count copies of the following scalar.
    Array,   ///< Active count, then Count copies of the following element.
    Record,  ///< Count following members in order.
};

/// Number of LayoutKind values.
inline constexpr usize LAYOUT_KIND_COUNT = 14;

/// One layout node. Vector, Array and Record nodes precede their children.
struct LayoutNode final
{
    /// Representation of this node.
    LayoutKind Kind = LayoutKind::Boolean;
    /// Vector length, array capacity or record member count. Zero for scalars.
    uint32 Count = 0;
};

/// Check packed bytes from an untrusted worker against a layout.
/// @param nodes One complete preorder layout.
/// @param bytes Exactly one value.
/// @return False for a malformed layout, a wrong size, an invalid Boolean, a nonfinite number, a count
/// above its capacity or nonzero unused elements.
[[nodiscard]] bool IsValidValue(BorrowedView<const LayoutNode> nodes, BorrowedView<const uint8> bytes) noexcept;

/// Check a scalar against an inclusive range given as packed scalars of the same kind.
/// @return False for a nonscalar layout, truncated bytes or a value outside the range.
[[nodiscard]] bool IsInsideBounds(LayoutKind kind,
                                  BorrowedView<const uint8> value,
                                  BorrowedView<const uint8> minimum,
                                  BorrowedView<const uint8> maximum) noexcept;
} // namespace ludus::runtime::render_callbacks
