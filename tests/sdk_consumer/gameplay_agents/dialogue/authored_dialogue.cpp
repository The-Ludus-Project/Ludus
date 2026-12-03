#include "authored_dialogue.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/parsing/json.hpp>

#include "dialogue_data.h"

namespace dialogue_fixture
{
namespace
{
using ludus::foundation::parsing::JsonDocument;
using ludus::foundation::parsing::JsonValue;
using ludus::foundation::parsing::ParseError;
using ludus::foundation::parsing::ParseStatus;

[[nodiscard]] uint32 ReadId(JsonValue value) noexcept
{
    uint64 number = 0;
    LUDUS_REQUIRE(value.Integer(number) == true && number <= ~uint32{0});
    return static_cast<uint32>(number);
}

[[nodiscard]] uint32 ReadOptionalId(JsonValue object, const char* field) noexcept
{
    const JsonValue value = object.Get(field);
    return value.Valid() == true ? ReadId(value) : 0;
}

[[nodiscard]] DialogueCue ReadCue(JsonValue value) noexcept
{
    if (value.Valid() == false)
    {
        return {};
    }
    LUDUS_REQUIRE(value.Array() == true && value.Count() == 2);
    return {ReadId(value.At(0)), ReadId(value.At(1)), DialogueActor::Addressed};
}

[[nodiscard]] DialogueAction ReadAction(JsonValue value) noexcept
{
    std::string_view action;
    LUDUS_REQUIRE(value.String(action) == true);
    if (action == "confirm")
    {
        return DialogueAction::Confirm;
    }
    if (action == "repeat")
    {
        return DialogueAction::Repeat;
    }
    if (action == "demonstrate")
    {
        return DialogueAction::Demonstrate;
    }
    LUDUS_REQUIRE(action == "follow");
    return DialogueAction::Follow;
}

[[nodiscard]] DialogueArgument ReadArgument(JsonValue value) noexcept
{
    std::string_view actor;
    if (value.String(actor) == true)
    {
        LUDUS_REQUIRE(actor == "player" || actor == "addressed");
        return {0, actor == "player" ? DialogueActor::Player : DialogueActor::Addressed};
    }
    return {ReadId(value), DialogueActor::None};
}

void ReadChoice(JsonValue value, AuthoredDialogue::Arguments& outArguments, DialogueChoice& outChoice) noexcept
{
    const JsonValue arguments = value.Get("arguments");
    const JsonValue wait = value.Get("waitForCue");
    outChoice.Id = ReadId(value.Get("id"));
    outChoice.Text = ReadId(value.Get("text"));
    outChoice.Action = ReadAction(value.Get("action"));
    outChoice.Predicate = ReadOptionalId(value, "predicate");
    outChoice.Operation = ReadOptionalId(value, "operation");
    outChoice.Target = ReadOptionalId(value, "target");
    if (wait.Valid() == true)
    {
        LUDUS_REQUIRE(wait.Boolean(outChoice.ShouldWaitForPresentation) == true);
    }
    if (arguments.Valid() == true)
    {
        LUDUS_REQUIRE(arguments.Array() == true && arguments.Count() <= ARGUMENT_CAPACITY);
        for (usize index = 0; index < arguments.Count(); ++index)
        {
            outArguments[index] = ReadArgument(arguments.At(index));
        }
        outChoice.Arguments = {outArguments.GetData(), arguments.Count()};
    }
}

[[nodiscard]] usize ReadCatalog(JsonValue list, AuthoredDialogue::CatalogIds& outIds) noexcept
{
    LUDUS_REQUIRE(list.Array() == true && list.Count() <= CATALOG_CAPACITY);
    for (usize index = 0; index < list.Count(); ++index)
    {
        outIds[index] = ReadId(list.At(index));
    }
    return list.Count();
}
} // namespace

void LoadAuthoredDialogue(AuthoredDialogue& outDialogue) noexcept
{
    // The fixture loads one immutable asset. This document retains its localized string storage.
    static JsonDocument document;
    ParseError error;
    LUDUS_REQUIRE(document.Read(DIALOGUE_JSON, error) == ParseStatus::Ok);
    const JsonValue root = document.Root();
    const JsonValue texts = root.Get("texts");
    LUDUS_REQUIRE(texts.Array() == true && texts.Count() <= CATALOG_CAPACITY);
    outDialogue.TextCount = texts.Count();
    for (usize index = 0; index < texts.Count(); ++index)
    {
        const JsonValue text = texts.At(index);
        outDialogue.TextIds[index] = ReadId(text.Get("id"));
        LUDUS_REQUIRE(text.Get("value").String(outDialogue.TextValues[index]) == true);
    }
    outDialogue.GestureCount = ReadCatalog(root.Get("gestures"), outDialogue.Gestures);
    outDialogue.PredicateCount = ReadCatalog(root.Get("predicates"), outDialogue.Predicates);

    const JsonValue nodes = root.Get("nodes");
    LUDUS_REQUIRE(nodes.Array() == true && nodes.Count() <= NODE_CAPACITY);
    outDialogue.NodeCount = nodes.Count();
    for (usize nodeIndex = 0; nodeIndex < nodes.Count(); ++nodeIndex)
    {
        const JsonValue node = nodes.At(nodeIndex);
        const JsonValue choices = node.Get("choices");
        LUDUS_REQUIRE(choices.Array() == true && choices.Count() <= CHOICE_CAPACITY);
        AuthoredDialogue::Choices& authoredChoices = outDialogue.NodeChoices[nodeIndex];
        outDialogue.Nodes[nodeIndex] =
        {
            .Id = ReadId(node.Get("id")),
            .Line = ReadCue(node.Get("line")),
            .Demonstration = ReadCue(node.Get("demo")),
            .Choices = {authoredChoices.GetData(), choices.Count()},
        };
        for (usize choiceIndex = 0; choiceIndex < choices.Count(); ++choiceIndex)
        {
            ReadChoice(choices.At(choiceIndex),
                       outDialogue.ChoiceArguments[nodeIndex][choiceIndex],
                       authoredChoices[choiceIndex]);
        }
    }
}

DialogueDefinition AuthoredDialogue::GetDefinition(uint32 entry) const noexcept
{
    return {entry, {Nodes.GetData(), NodeCount}};
}

DialogueCatalog AuthoredDialogue::GetCatalog() const noexcept
{
    return {{TextIds.GetData(), TextCount}, {Gestures.GetData(), GestureCount}, {Predicates.GetData(), PredicateCount}};
}

std::string_view AuthoredDialogue::GetText(uint32 id) const noexcept
{
    for (usize index = 0; index < TextCount; ++index)
    {
        if (TextIds[index] == id)
        {
            return TextValues[index];
        }
    }
    return {};
}
} // namespace dialogue_fixture
