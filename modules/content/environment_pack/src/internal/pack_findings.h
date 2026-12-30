#pragma once

// Finding assembly shared by the environment pack readers, resolver and installer.

#include <ludus/content/environment_pack/environment_pack.h>
#include <ludus/content/procedural/biome/biome_definition.h>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/strings/string.hpp>

#include <initializer_list>
#include <string_view>

namespace ludus::content::environment_pack
{
/// Whether two pack, biome, slot or profile identifiers are the same.
[[nodiscard]] inline bool AreSameId(const PackIdentifier& left, const PackIdentifier& right) noexcept
{
    return left.GetView() == right.GetView();
}

/// Decimal digits of the largest uint64.
inline constexpr usize MAX_UNSIGNED_DIGITS = 20;
/// Decimal text of one unsigned integer.
using UnsignedText = foundation::StaticString<MAX_UNSIGNED_DIGITS>;

/// Decimal text of an unsigned integer.
[[nodiscard]] UnsignedText FormatUnsigned(uint64 value) noexcept;

/// One message segment: borrowed text, or the digits of a number. Lives for one full expression.
class TextPart final
{
public:
    /// Borrow text.
    TextPart(std::string_view text) noexcept : mText(text) {}
    /// Borrow a literal.
    TextPart(const char* text) noexcept : mText(text) {}
    /// Borrow a bounded string.
    template <usize CAPACITY>
    TextPart(const foundation::StaticString<CAPACITY>& text) noexcept : mText(text.GetView())
    {
    }
    /// Borrow a bounded content text.
    template <usize CAPACITY>
    TextPart(const content::Text<CAPACITY>& text) noexcept : mText(text.View())
    {
    }
    /// Format a number.
    template <foundation::UnsignedInteger ValueType>
    TextPart(ValueType value) noexcept : mDigits(FormatUnsigned(value)), mIsNumber(true)
    {
    }

    [[nodiscard]] std::string_view GetText() const& noexcept
    {
        return mIsNumber == true ? mDigits.GetView() : mText;
    }

private:
    std::string_view mText;
    UnsignedText mDigits{};
    bool mIsNumber = false;
};

/// Message segments in reading order; views are borrowed for the call.
using TextParts = std::initializer_list<TextPart>;

/// Join parts into a bounded text, truncating at its capacity.
void AssignParts(content::MessageText& outText, TextParts parts) noexcept;
/// Join parts into a bounded binding path, truncating at its capacity.
void AssignParts(PackBindingPath& outText, TextParts parts) noexcept;
/// Join parts into an owned string; false when storage cannot be allocated.
[[nodiscard]] bool TryJoin(foundation::String& outText, TextParts parts) noexcept;

/// Collects findings into a caller's PackFindings and derives the operation's status.
class FindingCollector final
{
public:
    /// Clears the findings it will fill.
    explicit FindingCollector(PackFindings& outFindings) noexcept;

    /// Name the pack that owns the following findings; empty for the project or a library.
    void SetPack(const PackIdentifier& pack) noexcept
    {
        mPack = pack;
    }
    /// Add a blocking finding.
    void Reject(PackFindingCode code, TextParts binding, TextParts message, TextParts repair) noexcept
    {
        add(code, true, binding, message, repair);
    }
    /// Add a finding that does not block the operation.
    void Warn(PackFindingCode code, TextParts binding, TextParts message, TextParts repair) noexcept
    {
        add(code, false, binding, message, repair);
    }
    /// Add a biome finding below a binding prefix such as "definitions[meadow]".
    void RejectBiome(std::string_view prefix, const procedural::BiomeDiagnostic& diagnostic) noexcept;
    /// Add another operation's findings. A finding without a pack belongs to the current one and is
    /// prefixed with the source it came from.
    void Append(const PackFindings& findings, std::string_view source) noexcept;
    /// Record an allocation failure; it supersedes the findings.
    void FailAllocation() noexcept
    {
        mHasFailedAllocation = true;
    }
    /// Whether nothing blocks the operation so far.
    [[nodiscard]] bool IsOk() const noexcept
    {
        return mHasRejected == false && mHasFailedAllocation == false;
    }
    /// Success, Rejected or AllocationFailed.
    [[nodiscard]] PackStatus GetStatus() const noexcept;

private:
    void add(PackFindingCode code, bool isBlocking, TextParts binding, TextParts message, TextParts repair) noexcept;

    PackFindings& mFindings;
    PackIdentifier mPack{};
    bool mHasRejected = false;
    bool mHasFailedAllocation = false;
};
} // namespace ludus::content::environment_pack
