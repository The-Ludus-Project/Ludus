#pragma once

// Readers and rules shared by the construction kit and assembly sources, their placement and the resolver.

#include "source_elements.h"

#include <ludus/content/environment_pack/construction_kit.h>

#include <string_view>

namespace ludus::content::environment_pack
{
/// Bytes of a formatted decimal: a sign, nine integer digits, a point and two decimals.
inline constexpr usize MAX_DECIMAL_BYTES = 16;
/// Decimal text for messages, rounded to two decimals without trailing zeros.
using DecimalText = foundation::StaticString<MAX_DECIMAL_BYTES>;
[[nodiscard]] DecimalText FormatDecimal(float64 value) noexcept;

/// Read a finite number in [minimum, maximum]; a missing optional member leaves outValue unchanged.
[[nodiscard]] bool ReadNumber(SourceReader& inoutReader,
                              parsing::JsonValue object,
                              std::string_view path,
                              const char* member,
                              bool isRequired,
                              float64 minimum,
                              float64 maximum,
                              float64& outValue) noexcept;
/// Read [x, y, z] with every element in [-limit, limit].
[[nodiscard]] bool ReadVector(SourceReader& inoutReader,
                              parsing::JsonValue object,
                              std::string_view path,
                              const char* member,
                              float64 limit,
                              foundation::math::Vector3d& outVector) noexcept;
/// Read a yaw or facing angle in (-360, 360) and wrap it to [0, 360); a missing optional member means zero.
[[nodiscard]] bool ReadDegrees(SourceReader& inoutReader,
                               parsing::JsonValue object,
                               std::string_view path,
                               const char* member,
                               bool isRequired,
                               float64& outDegrees) noexcept;
/// Read an optional condition; outIsPresent tells whether the member exists.
[[nodiscard]] bool ReadCondition(SourceReader& inoutReader,
                                 parsing::JsonValue object,
                                 std::string_view path,
                                 KitCondition& outCondition,
                                 bool& outIsPresent) noexcept;
/// Write a member holding [x, y, z].
void WriteVector(CanonicalWriter& inoutWriter,
                 std::string_view name,
                 const foundation::math::Vector3d& vector) noexcept;
/// Write a member holding a number.
void WriteNumber(CanonicalWriter& inoutWriter, std::string_view name, float64 value) noexcept;

/// Wrap a finite angle to [0, 360).
[[nodiscard]] float64 WrapDegrees(float64 degrees) noexcept;

/// Index of the element whose Id is id, or the array's size when there is none.
template <typename ElementType>
[[nodiscard]] usize FindById(const foundation::Array<ElementType>& items, std::string_view id) noexcept
{
    usize index = 0;
    while (index < items.GetSize() && items[index].Id.GetView() != id)
    {
        ++index;
    }
    return index;
}

/// Report every socket that one piece has and the other lacks, or that differs. `piece` stands in for `original`, so
/// both must fit the same place.
/// @param reason What the piece is, for example "variant" or "replacement".
void CheckSameSockets(const KitPiece& original,
                      const KitPiece& piece,
                      std::string_view reason,
                      FindingCollector& inoutFindings) noexcept;
/// Check the references and the variant rules of one piece of a merged kit; see ValidateConstructionKit.
void CheckKitPiece(const ConstructionKit& kit, const KitPiece& piece, FindingCollector& inoutFindings) noexcept;
} // namespace ludus::content::environment_pack
