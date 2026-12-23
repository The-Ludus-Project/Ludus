#include <ludus/runtime/render_callbacks/value_codec.hpp>

namespace ludus::runtime::render_callbacks
{
namespace
{
/// Matches the tool's four aggregate levels plus the scalar below them.
constexpr usize MAX_LAYOUT_DEPTH = 5;

/// Walks one preorder layout beside the packed bytes.
class Validator final
{
public:
    Validator(BorrowedView<const LayoutNode> nodes, BorrowedView<const uint8> bytes) noexcept
        : mNodes(nodes), mReader(bytes)
    {
    }

    /// Check the subtree at inoutNode and advance past it. Unused array elements must be zero.
    [[nodiscard]] bool Check(usize& inoutNode, bool isUnused, usize depth) noexcept
    {
        if (depth >= MAX_LAYOUT_DEPTH || inoutNode >= mNodes.GetSize())
        {
            return false;
        }
        const LayoutNode node = mNodes[inoutNode++];
        switch (node.Kind)
        {
            case LayoutKind::Boolean:
                return checkScalar<bool>(isUnused);
            case LayoutKind::Int8:
                return checkScalar<foundation::int8>(isUnused);
            case LayoutKind::Int16:
                return checkScalar<foundation::int16>(isUnused);
            case LayoutKind::Int32:
                return checkScalar<foundation::int32>(isUnused);
            case LayoutKind::Int64:
                return checkScalar<foundation::int64>(isUnused);
            case LayoutKind::UInt8:
                return checkScalar<foundation::uint8>(isUnused);
            case LayoutKind::UInt16:
                return checkScalar<foundation::uint16>(isUnused);
            case LayoutKind::UInt32:
                return checkScalar<foundation::uint32>(isUnused);
            case LayoutKind::UInt64:
                return checkScalar<foundation::uint64>(isUnused);
            case LayoutKind::Float32:
                return checkScalar<foundation::float32>(isUnused);
            case LayoutKind::Float64:
                return checkScalar<foundation::float64>(isUnused);
            case LayoutKind::Vector:
            case LayoutKind::Array:
                return checkElements(node, inoutNode, isUnused, depth);
            case LayoutKind::Record:
                for (uint32 member = 0; member < node.Count; ++member)
                {
                    if (Check(inoutNode, isUnused, depth + 1) == false)
                    {
                        return false;
                    }
                }
                return node.Count != 0;
        }
        return false;
    }

    [[nodiscard]] bool IsComplete() const noexcept
    {
        return mReader.IsComplete();
    }

private:
    template <typename Scalar>
    [[nodiscard]] bool checkScalar(bool isUnused) noexcept
    {
        Scalar value{};
        return mReader.Transfer(value) == true &&
               (isUnused == false || std::bit_cast<typename detail::Word<sizeof(Scalar)>::Type>(value) == 0);
    }

    [[nodiscard]] bool checkElements(LayoutNode node, usize& inoutNode, bool isUnused, usize depth) noexcept
    {
        uint32 active = node.Count;
        if (node.Kind == LayoutKind::Array &&
            (mReader.Transfer(active) == false || active > node.Count || (isUnused == true && active != 0)))
        {
            return false;
        }
        const usize child = inoutNode;
        for (uint32 index = 0; index < node.Count; ++index)
        {
            inoutNode = child;
            if (Check(inoutNode, isUnused == true || index >= active, depth + 1) == false)
            {
                return false;
            }
        }
        return node.Count != 0;
    }

    BorrowedView<const LayoutNode> mNodes;
    ValueReader mReader;
};

template <typename Scalar>
bool IsInside(BorrowedView<const uint8> value,
              BorrowedView<const uint8> minimum,
              BorrowedView<const uint8> maximum) noexcept
{
    Scalar current{};
    Scalar low{};
    Scalar high{};
    return ValueReader(value).Transfer(current) == true && ValueReader(minimum).Transfer(low) == true &&
           ValueReader(maximum).Transfer(high) == true && current >= low && current <= high;
}
} // namespace

bool IsValidValue(BorrowedView<const LayoutNode> nodes, BorrowedView<const uint8> bytes) noexcept
{
    if (nodes.IsValid() == false || bytes.IsValid() == false)
    {
        return false;
    }
    Validator validator(nodes, bytes);
    usize node = 0;
    return validator.Check(node, false, 0) == true && node == nodes.GetSize() && validator.IsComplete() == true;
}

bool IsInsideBounds(LayoutKind kind,
                    BorrowedView<const uint8> value,
                    BorrowedView<const uint8> minimum,
                    BorrowedView<const uint8> maximum) noexcept
{
    switch (kind)
    {
        case LayoutKind::Int8:
            return IsInside<foundation::int8>(value, minimum, maximum);
        case LayoutKind::Int16:
            return IsInside<foundation::int16>(value, minimum, maximum);
        case LayoutKind::Int32:
            return IsInside<foundation::int32>(value, minimum, maximum);
        case LayoutKind::Int64:
            return IsInside<foundation::int64>(value, minimum, maximum);
        case LayoutKind::UInt8:
            return IsInside<foundation::uint8>(value, minimum, maximum);
        case LayoutKind::UInt16:
            return IsInside<foundation::uint16>(value, minimum, maximum);
        case LayoutKind::UInt32:
            return IsInside<foundation::uint32>(value, minimum, maximum);
        case LayoutKind::UInt64:
            return IsInside<foundation::uint64>(value, minimum, maximum);
        case LayoutKind::Float32:
            return IsInside<foundation::float32>(value, minimum, maximum);
        case LayoutKind::Float64:
            return IsInside<foundation::float64>(value, minimum, maximum);
        case LayoutKind::Boolean:
        case LayoutKind::Vector:
        case LayoutKind::Array:
        case LayoutKind::Record:
            break;
    }
    return false;
}
} // namespace ludus::runtime::render_callbacks
