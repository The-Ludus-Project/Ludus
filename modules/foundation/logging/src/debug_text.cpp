#include <ludus/foundation/logging/debug_text.hpp>

#include <ludus/foundation/strings/status.hpp>
#include <ludus/foundation/strings/utf8.hpp>

namespace ludus::foundation::logging
{
namespace
{
template <usize Capacity>
bool CopyField(BorrowedView<const char> bytes, StaticString<Capacity>& outText) noexcept
{
    if (bytes.IsValid() == false || bytes.GetSize() > Capacity + 1)
    {
        return false;
    }
    usize size = bytes.GetSize();
    if (size != 0 && bytes[size - 1] == '\0')
    {
        --size; // C++ literals include the terminator.
    }
    for (usize index = 0; index < size; ++index)
    {
        if (static_cast<uint8>(bytes[index]) < ' ')
        {
            return false;
        }
    }
    if (size == 0)
    {
        return true;
    }
    Utf8View validated;
    usize error = 0;
    return ValidateUtf8({bytes.GetDataOrNull(), size}, validated, error) == StringStatus::Ok &&
           outText.TryAssign(validated.GetView()) == StringStatus::Ok;
}
} // namespace

bool DebugTextSink::drop() noexcept
{
    if (mCount == 0)
    {
        mUpdates[0].Scope = mScope;
        mUpdates[0].Action = DebugAction::Loss;
        ++mCount;
    }
    if (mUpdates[0].Dropped != ~uint32{0})
    {
        ++mUpdates[0].Dropped;
    }
    return false;
}

bool DebugTextSink::append(const DebugUpdate& update) noexcept
{
    if (mUpdates[0].Action == DebugAction::Retire || update.Kind > DebugValueKind::Text ||
        update.Source.Freshness > DebugFreshness::Pending || mScope.Session == 0 || mScope.View == 0 ||
        mScope.Owner == 0 || mScope.Generation == 0)
    {
        return drop();
    }
    usize slot = mCount;
    if (mUpdates[0].Action == DebugAction::Loss)
    {
        slot = 0;
    }
    else if (update.Action == DebugAction::Print)
    {
        if (mCount != 0)
        {
            DebugUpdate& last = mUpdates[mCount - 1];
            if (last.Action == DebugAction::Print && last.Text.GetView() == update.Text.GetView() &&
                last.Source.Asset == update.Source.Asset && last.Source.Line == update.Source.Line)
            {
                if (last.Count == ~uint32{0})
                {
                    return drop();
                }
                ++last.Count;
                last.Source = update.Source;
                return true;
            }
        }
    }
    else
    {
        for (usize index = 0; index < mCount; ++index)
        {
            if (mUpdates[index].Key.GetView() == update.Key.GetView())
            {
                slot = index;
                break;
            }
        }
    }
    if (slot == MAX_DEBUG_UPDATES)
    {
        return drop();
    }
    const uint32 dropped = mUpdates[slot].Dropped;
    mUpdates[slot] = update;
    mUpdates[slot].Dropped = dropped;
    if (slot == mCount)
    {
        ++mCount;
    }
    return true;
}

bool DebugTextSink::Print(BorrowedView<const char> text, DebugSource source) noexcept
{
    DebugUpdate update;
    update.Scope = mScope;
    update.Source = source;
    update.Kind = DebugValueKind::Text;
    if (CopyField(text, update.Text) == false || update.Text.IsEmpty() == true)
    {
        return drop();
    }
    return append(update);
}

bool DebugTextSink::Watch(BorrowedView<const char> key,
                          BorrowedView<const char> label,
                          DebugValue value,
                          BorrowedView<const char> unit,
                          DebugSource source) noexcept
{
    DebugUpdate update;
    update.Scope = mScope;
    update.Source = source;
    update.Action = DebugAction::Watch;
    update.Kind = value.Kind;
    update.Number = value.Number;
    if (CopyField(key, update.Key) == false || update.Key.IsEmpty() == true ||
        CopyField(label, update.Label) == false || update.Label.IsEmpty() == true ||
        CopyField(unit, update.Unit) == false ||
        (value.Kind == DebugValueKind::Text && CopyField(value.Text, update.Text) == false) ||
        (value.Kind == DebugValueKind::Boolean && value.Number != 0 && value.Number != 1))
    {
        return drop();
    }
    return append(update);
}

bool DebugTextSink::Clear(BorrowedView<const char> key) noexcept
{
    DebugUpdate update;
    update.Scope = mScope;
    update.Action = DebugAction::Clear;
    if (CopyField(key, update.Key) == false || update.Key.IsEmpty() == true)
    {
        return drop();
    }
    return append(update);
}

void DebugTextSink::Retire() noexcept
{
    mCount = 1;
    mUpdates[0] = {};
    mUpdates[0].Scope = mScope;
    mUpdates[0].Action = DebugAction::Retire;
}
} // namespace ludus::foundation::logging
