#pragma once

// Array members of environment pack, kit and assembly sources: element readers, duplicate checks and ordering.

#include "pack_json.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/sort.hpp>

#include <string_view>
#include <utility>

namespace ludus::content::environment_pack
{
/// Append an element, reporting an allocation failure.
template <typename ElementType>
[[nodiscard]] bool
TryAppend(foundation::Array<ElementType>& inoutItems, ElementType element, FindingCollector& inoutFindings) noexcept
{
    if (inoutItems.TryAdd(std::move(element)) == false)
    {
        inoutFindings.FailAllocation();
        return false;
    }
    return true;
}

/// Read each element of an array member through a callable that takes (element, path) and returns whether it is valid.
/// Every element is read, so one pass reports each problem.
template <typename ReadType>
[[nodiscard]] bool ReadElements(SourceReader& inoutReader,
                                parsing::JsonValue object,
                                std::string_view path,
                                const char* member,
                                bool isRequired,
                                usize maximum,
                                const ReadType& read) noexcept
{
    parsing::JsonValue array;
    if (inoutReader.ReadArray(object, path, member, isRequired, maximum, array) == false)
    {
        return false;
    }
    const PackBindingPath arrayPath = MakeMemberPath(path, member);
    parsing::JsonArrayReader elements(array);
    bool isOk = true;
    usize index = 0;
    for (parsing::JsonValue element = elements.ReadNext(); element.Valid() == true; element = elements.ReadNext())
    {
        const PackBindingPath elementPath = MakeElementPath(arrayPath.GetView(), index);
        isOk = read(element, elementPath.GetView()) == true && isOk == true;
        ++index;
    }
    return isOk;
}

template <typename ElementType, typename GetType>
void SortByIdentity(foundation::Array<ElementType>& inoutItems, const GetType& getIdentity) noexcept
{
    foundation::Sort(inoutItems.GetData(),
                     inoutItems.GetSize(),
                     [&](const ElementType& left, const ElementType& right) noexcept {
                         return getIdentity(left) < getIdentity(right);
                     });
}

/// Report the first two elements that share an identity.
template <typename ElementType, typename GetType>
[[nodiscard]] bool AreUnique(const foundation::Array<ElementType>& items,
                             std::string_view member,
                             const GetType& getIdentity,
                             FindingCollector& inoutFindings) noexcept
{
    for (usize i = 0; i < items.GetSize(); ++i)
    {
        for (usize j = 0; j < i; ++j)
        {
            if (getIdentity(items[i]) == getIdentity(items[j]))
            {
                inoutFindings.Reject(PackFindingCode::DuplicateIdentifier,
                                     {MakeElementPath(member, i)},
                                     {"'", getIdentity(items[i]), "' appears twice in '", member, "'."},
                                     {"Remove or rename one of the two entries."});
                return false;
            }
        }
    }
    return true;
}

template <typename ElementType>
[[nodiscard]] bool TryCopy(const foundation::Array<ElementType>& source,
                           foundation::Array<ElementType>& outCopy) noexcept
{
    foundation::Array<ElementType> copy;
    if (copy.TryAddRange(source.AsView()) == false)
    {
        return false;
    }
    outCopy.Swap(copy);
    return true;
}

/// Read an array of contained path strings with a required suffix.
[[nodiscard]] bool ReadFiles(SourceReader& inoutReader,
                             parsing::JsonValue root,
                             const char* member,
                             std::string_view suffix,
                             usize maximum,
                             foundation::Array<content::ResourcePath>& outPaths) noexcept;
} // namespace ludus::content::environment_pack
