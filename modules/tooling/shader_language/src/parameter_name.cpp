#include "internal/parameter_name.hpp"

#include <ludus/foundation/base/core.h>

#include "internal/name_style.hpp"

namespace ludus::tooling::shader_language::internal
{
FixText MakeUnprefixedName(std::string_view name, ParameterDirection direction, bool isBool) noexcept
{
    FixText result;
    if (direction != ParameterDirection::Out && direction != ParameterDirection::Inout)
    {
        return result;
    }
    const std::string_view prefix = direction == ParameterDirection::Out ? "out" : "inout";
    if (HasWordPrefix(name, prefix) == false)
    {
        return result;
    }
    const std::string_view repeated = direction == ParameterDirection::Out ? "Out" : "Inout";
    std::string_view rest = name.substr(prefix.size());
    while (HasWordPrefix(rest, repeated) == true)
    {
        rest.remove_prefix(repeated.size());
    }
    const char first = ToLower(rest[0]);
    const bool shouldAskQuestion = isBool == true && IsQuestion(rest, true) == false;
    const bool isStored = shouldAskQuestion == true
                              ? result.TryAssign("is") == foundation::StringStatus::Ok &&
                                    result.TryAppend(rest) == foundation::StringStatus::Ok
                              : result.TryAssign(std::string_view(&first, 1)) == foundation::StringStatus::Ok &&
                                    result.TryAppend(rest.substr(1)) == foundation::StringStatus::Ok;
    return isStored == true ? result : FixText{};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the older name, then the current one.
bool IsPrefixedNameOf(std::string_view label, std::string_view name, ParameterDirection direction, bool isBool) noexcept
{
    const FixText unprefixed = MakeUnprefixedName(label, direction, isBool);
    return unprefixed.IsEmpty() == false && unprefixed.GetView() == name;
}
} // namespace ludus::tooling::shader_language::internal
