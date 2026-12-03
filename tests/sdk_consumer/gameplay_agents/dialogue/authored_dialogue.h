#pragma once

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/runtime/behavior/dialogue.h>

#include <string_view>

namespace dialogue_fixture
{
using namespace ludus::foundation;
using namespace ludus::runtime::behavior;

inline constexpr usize NODE_CAPACITY = 12;
inline constexpr usize CHOICE_CAPACITY = 8;
inline constexpr usize ARGUMENT_CAPACITY = 4;
inline constexpr usize CATALOG_CAPACITY = 32;

struct AuthoredDialogue final
{
    using Arguments = StaticArray<DialogueArgument, ARGUMENT_CAPACITY>;
    using NodeArguments = StaticArray<Arguments, CHOICE_CAPACITY>;
    using Choices = StaticArray<DialogueChoice, CHOICE_CAPACITY>;
    using CatalogIds = StaticArray<uint32, CATALOG_CAPACITY>;

    StaticArray<DialogueNode, NODE_CAPACITY> Nodes{};
    StaticArray<Choices, NODE_CAPACITY> NodeChoices{};
    StaticArray<NodeArguments, NODE_CAPACITY> ChoiceArguments{};
    CatalogIds TextIds{};
    CatalogIds Gestures{};
    CatalogIds Predicates{};
    StaticArray<std::string_view, CATALOG_CAPACITY> TextValues{};
    usize NodeCount = 0;
    usize TextCount = 0;
    usize GestureCount = 0;
    usize PredicateCount = 0;

    [[nodiscard]] DialogueDefinition GetDefinition(uint32 entry) const noexcept;
    [[nodiscard]] DialogueCatalog GetCatalog() const noexcept;
    [[nodiscard]] std::string_view GetText(uint32 id) const noexcept;
};

void LoadAuthoredDialogue(AuthoredDialogue& outDialogue) noexcept;
} // namespace dialogue_fixture
