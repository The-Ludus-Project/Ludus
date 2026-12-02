#include "internal/document_save.h"
#include "internal/project_descriptor_reader.h"

#include <catch2/catch_test_macros.hpp>

using namespace ludus::editor;

TEST_CASE("A headless project read publishes only a complete descriptor", "[editor][document]")
{
    constexpr char PROJECT[] = R"({"version":2,"name":"Studio","provider":"cmake","source_dir":".",
        "preset":"macos-clang-development","target":"sample","run":{"cwd":"data","args":["","level A"]},
        "engine":{"version":"0.1.0","components":["FoundationBase"]},"template":{"id":"sample","version":1.0}})";
    ProjectDescriptorReader reader;
    REQUIRE(reader.Read({PROJECT, sizeof(PROJECT) - 1}).Status == DescriptorReadStatus::Ok);
    CHECK(std::string_view(reader.GetFields().Name.GetDataOrNull(), reader.GetFields().Name.GetSize()) == "Studio");
    CHECK(reader.GetFields().Arguments.Count() == 2);
    CHECK(reader.GetFields().TemplateVersion == 1);
    constexpr char INVALID[] = R"({"version":2,"version":1})";
    CHECK(reader.Read({INVALID, sizeof(INVALID) - 1}).Status == DescriptorReadStatus::InvalidProject);
    CHECK(reader.GetFields().Name.IsEmpty() == true);
    CHECK(reader.Read({nullptr, 1}).Status == DescriptorReadStatus::InvalidProject);
}

TEST_CASE("Only matching saved content or a missing new destination reaches publication", "[editor][document]")
{
    constexpr int BASELINE = 1;
    int writes = 0;
    const auto publish = [&writes]() {
        ++writes;
        return true;
    };
    CHECK(PublishDocumentSave(&BASELINE, DestinationState::Unreadable, BASELINE, publish) ==
          DocumentSaveStatus::Unreadable);
    CHECK(PublishDocumentSave(&BASELINE, DestinationState::Missing, 0, publish) == DocumentSaveStatus::Deleted);
    CHECK(PublishDocumentSave(&BASELINE, DestinationState::Readable, 2, publish) == DocumentSaveStatus::Changed);
    const int* newDestinationOrNull = nullptr;
    CHECK(PublishDocumentSave(newDestinationOrNull, DestinationState::Readable, 0, publish) ==
          DocumentSaveStatus::Appeared);
    CHECK(writes == 0);
    CHECK(PublishDocumentSave(newDestinationOrNull, DestinationState::Missing, 0, publish) ==
          DocumentSaveStatus::Saved);
    CHECK(PublishDocumentSave(&BASELINE, DestinationState::Readable, BASELINE, publish) == DocumentSaveStatus::Saved);
    CHECK(writes == 2);
    CHECK(PublishDocumentSave(&BASELINE, DestinationState::Readable, BASELINE, []() { return false; }) ==
          DocumentSaveStatus::WriteFailed);
}
