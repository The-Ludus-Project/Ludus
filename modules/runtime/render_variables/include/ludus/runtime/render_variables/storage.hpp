#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/identity/handle.hpp>
#include <ludus/foundation/identity/lifetime.hpp>

#include <type_traits>

namespace ludus::runtime::variables
{
using foundation::uint32;
using foundation::uint64;
using foundation::usize;

/// Reset boundary of one compiled declaration.
enum class Scope : foundation::uint8
{
    /// One preview or Play session.
    Project,
    /// One outermost World or standalone scene activation.
    Target,
    /// Accepted graph and configuration in a target.
    Graph,
    /// View incarnation in a target, independent of graph replacement.
    View,
    /// Presentation shared by the session's views.
    Frame,
    /// Logical execution shared by retries and bands.
    Render,
    /// Frozen capture run across multiple renders.
    Capture,
};

/// Host-issued identities. Zero means absent. Never reuse an identity within its parent lifetime.
/// A nonzero Capture isolates *all* scopes from live writes, including Project.
struct Context final
{
    /// Running project session, distinct even for two plays of the same project.
    uint64 Session = 0;
    /// Activation serial, renewed on re-entry even for the same asset.
    uint64 Target = 0;
    /// Accepted graph/configuration incarnation within Target.
    uint64 Graph = 0;
    /// View incarnation within Target.
    uint64 View = 0;
    /// Presentation serial within Session.
    uint64 Frame = 0;
    /// Increasing execution serial within the view/graph pair.
    uint64 Render = 0;
    /// Run identity within Session, zero for live work.
    uint64 Capture = 0;

    /// Compare every identity in two projected keys.
    constexpr bool operator==(const Context&) const noexcept = default;
};

/// Project an invocation onto its owning scope. On a missing identity leave outKey unchanged.
[[nodiscard]] constexpr bool MakeKey(Scope scope, const Context& context, Context& outKey) noexcept
{
    Context key{ .Session = context.Session, .Capture = context.Capture };
    if (key.Session == 0)
    {
        return false;
    }
    switch (scope)
    {
        case Scope::Project:
            break;
        case Scope::Capture:
            if (key.Capture == 0)
            {
                return false;
            }
            break;
        case Scope::Frame:
            key.Frame = context.Frame;
            if (key.Frame == 0)
            {
                return false;
            }
            break;
        case Scope::Target:
        case Scope::Graph:
        case Scope::View:
        case Scope::Render:
            key.Target = context.Target;
            if (key.Target == 0)
            {
                return false;
            }
            if (scope == Scope::Graph || scope == Scope::Render)
            {
                key.Graph = context.Graph;
                if (key.Graph == 0)
                {
                    return false;
                }
            }
            if (scope == Scope::View || scope == Scope::Render)
            {
                key.View = context.View;
                if (key.View == 0)
                {
                    return false;
                }
            }
            if (scope == Scope::Render)
            {
                key.Render = context.Render;
                if (key.Render == 0)
                {
                    return false;
                }
            }
            break;
    }
    outKey = key;
    return true;
}

/// Read result. A zero value is Ready only after initialization or successful publication.
enum class State : foundation::uint8
{
    /// Missing, retired or ungranted instance.
    Denied,
    /// Computed value without a result yet.
    Unset,
    /// Producer outstanding.
    Pending,
    /// Producer reported failure.
    Failed,
    /// A typed value is available.
    Ready,
};

/// Fixed-capacity data with a checked active prefix. The compiler validates Count on publication.
template <typename Element, usize Capacity>
struct Sequence final
{
    /// Number of active elements, at most Capacity.
    uint32 Count = 0;
    /// Inline payload. Only the active prefix is part of the value.
    foundation::StaticArray<Element, Capacity> Elements{};
};

/// Host-side storage for one generated declaration. Single host thread, no allocation.
/// Open on admission, cache the typed handle, and retire at the scope boundary. Stage
/// transactions in a value copy and publish the copy only on success. Handles to new
/// instances in a discarded copy cannot alias later admissions. Never persist this state.
template <typename Declaration>
class Column final
{
public:
    /// Checked native type from the selected catalog.
    using Value = typename Declaration::Value;
    /// Local instance token, valid only in the issuing column and its transaction copies.
    using Instance = foundation::identity::Handle<Declaration>;

    /// Reuse a live key or initialize from its declaration. Missing context, exhausted
    /// identities or a full pool return false and preserve outInstance.
    [[nodiscard]] bool Open(const Context& context, Instance& outInstance) noexcept
    {
        Context key;
        if (MakeKey(Declaration::LIFETIME, context, key) == false)
        {
            return false;
        }
        for (const Entry& entry : mEntries)
        {
            if (entry.Key == key && entry.IsFrozen == false)
            {
                outInstance = entry.Token;
                return true;
            }
        }
        Entry entry;
        entry.Key = key;
        if constexpr (Declaration::HAS_DEFAULT)
        {
            entry.Data = Declaration::MakeDefault();
            entry.Status = State::Ready;
        }
        return insert(entry, outInstance);
    }

    /// Copy a selected live input into a new private capture branch. Reject stale,
    /// unready or already forked inputs. Failure preserves outInstance.
    [[nodiscard]] bool Fork(Instance source, uint64 capture, Instance& outInstance) noexcept
    {
        if (contains(source) == false || capture == 0)
        {
            return false;
        }
        Entry copy = mEntries[source.Slot];
        if (copy.Key.Capture != 0 || copy.Status != State::Ready)
        {
            return false;
        }
        copy.Key.Capture = capture;
        copy.IsFrozen = false;
        for (const Entry& entry : mEntries)
        {
            if (entry.Key == copy.Key && entry.IsFrozen == false)
            {
                return false;
            }
        }
        return insert(copy, outInstance);
    }

    /// Retain the exact readable version for outstanding work. Shares the instance
    /// budget. Failure leaves outSnapshot unchanged. Retire on delivery or cancellation.
    [[nodiscard]] bool Freeze(Instance source, Instance& outSnapshot) noexcept
    {
        if (contains(source) == false || mEntries[source.Slot].Status != State::Ready)
        {
            return false;
        }
        Entry copy = mEntries[source.Slot];
        copy.IsFrozen = true;
        return insert(copy, outSnapshot);
    }

    /// Copy a granted value and revision on Ready only. Invocation is the selected plan's
    /// zero-based attachment index. Invalid handles and other readers return Denied.
    [[nodiscard]] State Read(Instance instance, usize invocation, Value& outValue, uint64& outVersion) const noexcept
    {
        if (contains(instance) == false || permits(Declaration::READERS, invocation) == false)
        {
            return State::Denied;
        }
        const Entry& entry = mEntries[instance.Slot];
        if (entry.Status == State::Ready)
        {
            outValue = entry.Data;
            outVersion = entry.Version;
        }
        return entry.Status;
    }

    /// Publish a validated value from the granted invocation. Rejected writes preserve state.
    [[nodiscard]] bool Write(Instance instance, usize invocation, const Value& value) noexcept
    {
        if (canWrite(instance, invocation) == false || Declaration::IsValid(value) == false)
        {
            return false;
        }
        publish(mEntries[instance.Slot], value);
        return true;
    }

    /// Mark a writable instance Pending or Failed without inventing a value. Other states reject.
    [[nodiscard]] bool Mark(Instance instance, usize invocation, State state) noexcept
    {
        if (canWrite(instance, invocation) == false || (state != State::Pending && state != State::Failed))
        {
            return false;
        }
        mEntries[instance.Slot].Status = state;
        return true;
    }

    /// Copy only the declared Render source into its View or explicitly selected Target.
    /// The host supplies a strictly increasing boundary serial per destination. Stale,
    /// cross-branch and out-of-bounds results reject atomically. Missing results follow
    /// the declaration's Keep or Reset policy. No borrowed input survives the call.
    template <typename Source>
        requires std::is_same_v<Source, typename Declaration::CarrySource>
    [[nodiscard]] bool Carry(Instance destination,
                             const Column<Source>& source,
                             typename Column<Source>::Instance producer,
                             uint64 serial) noexcept
    {
        if (contains(destination) == false || source.contains(producer) == false)
        {
            return false;
        }
        Entry& entry = mEntries[destination.Slot];
        const typename Column<Source>::Entry& result = source.mEntries[producer.Slot];
        Context key;
        if (entry.IsFrozen == true || entry.Version == MAX_VERSION || serial <= entry.LastBoundary ||
            MakeKey(Declaration::LIFETIME, result.Key, key) == false || key != entry.Key)
        {
            return false;
        }
        if (result.Status == State::Ready)
        {
            if (Declaration::IsValid(result.Data) == false)
            {
                return false;
            }
            publish(entry, result.Data);
        }
        else if constexpr (Declaration::RESET_MISSING)
        {
            publish(entry, Declaration::MakeDefault());
        }
        entry.LastBoundary = serial;
        return true;
    }

    /// End a live or retained lifetime. Returns false on stale or foreign tokens.
    [[nodiscard]] bool Retire(Instance instance) noexcept
    {
        if (contains(instance) == false)
        {
            return false;
        }
        mEntries[instance.Slot] = {};
        return true;
    }

private:
    template <typename>
    friend class Column;

    static constexpr uint64 MAX_VERSION = ~uint64{0};
    static constexpr usize MASK_BITS = 64;

    /// @cond INTERNAL
    struct Entry final
    {
        Context Key;
        Instance Token;
        Value Data{};
        State Status = State::Unset;
        bool IsFrozen = false;
        uint64 Version = 1;
        uint64 LastBoundary = 0;
    };
    /// @endcond

    [[nodiscard]] static LUDUS_INLINE bool permits(uint64 mask, usize invocation) noexcept
    {
        return invocation < MASK_BITS && (mask & (uint64{1} << invocation)) != 0;
    }

    [[nodiscard]] LUDUS_INLINE bool contains(Instance instance) const noexcept
    {
        return instance.Owner != 0 && instance.Slot < mEntries.GetSize() && mEntries[instance.Slot].Token == instance;
    }

    [[nodiscard]] bool canWrite(Instance instance, usize invocation) const noexcept
    {
        return contains(instance) == true && permits(Declaration::WRITERS, invocation) == true &&
               mEntries[instance.Slot].IsFrozen == false && mEntries[instance.Slot].Version != MAX_VERSION;
    }

    static void publish(Entry& inoutEntry, const Value& value) noexcept
    {
        inoutEntry.Data = value;
        inoutEntry.Status = State::Ready;
        ++inoutEntry.Version;
    }

    [[nodiscard]] bool insert(Entry entry, Instance& outInstance) noexcept
    {
        for (uint32 index = 0; index < mEntries.GetSize(); ++index)
        {
            if (mEntries[index].Token.IsNull() == true)
            {
                if (foundation::identity::TryIssueLifetimeId(entry.Token.Owner) !=
                    foundation::identity::LifetimeIdStatus::Success)
                {
                    return false;
                }
                entry.Token.Slot = index;
                entry.Token.Generation = foundation::identity::FIRST_GENERATION;
                mEntries[index] = entry;
                outInstance = entry.Token;
                return true;
            }
        }
        return false;
    }

    foundation::StaticArray<Entry, Declaration::CAPACITY> mEntries{};
};
} // namespace ludus::runtime::variables
