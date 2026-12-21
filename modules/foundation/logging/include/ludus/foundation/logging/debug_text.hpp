#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/strings/static_string.hpp>

namespace ludus::foundation::logging
{
/// Maximum distinct staged changes per producer invocation.
inline constexpr usize MAX_DEBUG_UPDATES = 8;
/// Maximum UTF-8 bytes in a watch key or label.
inline constexpr usize DEBUG_NAME_BYTES = 32;
/// Maximum UTF-8 bytes in the unit suffix.
inline constexpr usize DEBUG_UNIT_BYTES = 12;
/// Maximum UTF-8 bytes in an event or string value.
inline constexpr usize DEBUG_TEXT_BYTES = 80;

/// Routing assigned by the host. A replacement of an owner advances Generation.
struct DebugTextScope final
{
    uint64 Session = 1;    ///< Play session in this connection.
    uint64 View = 1;       ///< Destination within this session.
    uint64 Owner = 1;      ///< Producer instance within this view.
    uint64 Generation = 1; ///< Nonzero execution generation.
};

/// How to interpret a copied value.
enum class DebugValueKind : uint8
{
    Number,  ///< Binary64, including nonfinite diagnostics.
    Boolean, ///< Zero or one.
    Text,    ///< Plain UTF-8.
};

/// One borrowed value. The sink copies Text before returning.
struct DebugValue final
{
    DebugValueKind Kind = DebugValueKind::Number; ///< Active representation.
    float64 Number = 0;                           ///< Number or Boolean.
    BorrowedView<const char> Text{nullptr, 0};    ///< Used for Text only.
};

/// Producer's assessment of the sample at publication.
enum class DebugFreshness : uint8
{
    Current,  ///< Result of the current evaluation.
    Previous, ///< Retained earlier result.
    Pending,  ///< Replacement still outstanding.
};

/// Source information copied alongside a value, independent of display time.
struct DebugSource final
{
    uint64 Asset = 0;                                   ///< Project asset ID, zero if no script.
    uint64 Serial = 0;                                  ///< Producer frame, tick or run ID.
    uint32 Line = 0;                                    ///< One-based source line when known.
    DebugFreshness Freshness = DebugFreshness::Current; ///< Producer state.
};

/// Delivery semantics for a single owner.
enum class DebugAction : uint8
{
    Print,  ///< Short event on the host clock.
    Watch,  ///< Replace the named value.
    Clear,  ///< Remove the named value.
    Retire, ///< Forget this owner and reject further updates from this generation.
    Loss,   ///< Report discarded updates without a display row.
};

/// Self-contained, plain-text update. No pointers into the producer or VM.
struct DebugUpdate final
{
    DebugTextScope Scope;                         ///< Route in the receiving host.
    DebugSource Source;                           ///< Origin and sample identity.
    DebugAction Action = DebugAction::Print;      ///< Requested operation.
    DebugValueKind Kind = DebugValueKind::Number; ///< Interpretation of Number or Text.
    float64 Number = 0;                           ///< Typed numeric or boolean payload.
    StaticString<DEBUG_NAME_BYTES> Key;           ///< Owner-local identity.
    StaticString<DEBUG_NAME_BYTES> Label;         ///< Display label.
    StaticString<DEBUG_UNIT_BYTES> Unit;          ///< Optional unit suffix.
    StaticString<DEBUG_TEXT_BYTES> Text;          ///< Event or watched string.
    uint32 Count = 1;                             ///< Consecutive repetitions.
    uint32 Dropped = 0;                           ///< Updates rejected before delivery.
};

/// Allocation-free, single-threaded staging for one owner invocation. Inputs are borrowed only
/// during each call. Oversized, malformed or full submissions return false and count as drops.
/// Publish GetUpdates only on success of the owning operation, then start a new sink.
class DebugTextSink final
{
public:
    /// Use the default route for a dedicated connection.
    DebugTextSink() noexcept = default;
    /// Bind to the given nonzero identities.
    LUDUS_INLINE explicit DebugTextSink(DebugTextScope scope) noexcept : mScope(scope) {}
    /// Post a transient plain-text event. Consecutive identical events share a count.
    [[nodiscard]] bool Print(BorrowedView<const char> text, DebugSource source = {}) noexcept;
    /// Stage a typed sample. Repeated keys replace their slot before formatting.
    [[nodiscard]] bool Watch(BorrowedView<const char> key,
                             BorrowedView<const char> label,
                             DebugValue value,
                             BorrowedView<const char> unit = {},
                             DebugSource source = {}) noexcept;
    /// Remove this owner's row with the given key.
    [[nodiscard]] bool Clear(BorrowedView<const char> key) noexcept;
    /// Discard staged work and publish retirement instead.
    void Retire() noexcept;
    /// Borrow the staged updates, including loss reports, until mutation or destruction.
    [[nodiscard]] LUDUS_INLINE BorrowedView<const DebugUpdate> GetUpdates() const& noexcept
    {
        return {mUpdates.GetData(), mCount};
    }

private:
    bool append(const DebugUpdate& update) noexcept;
    bool drop() noexcept;
    DebugTextScope mScope;
    StaticArray<DebugUpdate, MAX_DEBUG_UPDATES> mUpdates{};
    usize mCount = 0;
};
} // namespace ludus::foundation::logging
