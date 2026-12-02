// Windowless entry point for the descriptor corpus. CTest passes the same JSON
// and expected verdict to native and Node-hosted WebAssembly executables.
#include "internal/document_save.h"
#include "internal/project_descriptor_reader.h"

#include <string_view>

int main(int count, char** arguments)
{
    constexpr int EXPECTED_ARGUMENT_COUNT = 3;
    if (count != EXPECTED_ARGUMENT_COUNT)
    {
        return 1;
    }
    const std::string_view bytes = arguments[1];
    const std::string_view expected = arguments[2];
    ludus::editor::ProjectDescriptorReader reader;
    using ludus::editor::DescriptorReadStatus;
    const DescriptorReadStatus status = reader.Read({bytes.data(), bytes.size()}).Status;
    if (status == DescriptorReadStatus::Ok)
    {
        using namespace ludus::editor;
        const int baseline = 1;
        int writes = 0;
        const auto publish = [&writes]() {
            ++writes;
            return true;
        };
        if (expected != "Ok" ||
            PublishDocumentSave(&baseline, DestinationState::Readable, 2, publish) != DocumentSaveStatus::Changed ||
            PublishDocumentSave(&baseline, DestinationState::Readable, baseline, publish) !=
                DocumentSaveStatus::Saved ||
            writes != 1)
        {
            return 1;
        }
        return 0;
    }
    if ((status == DescriptorReadStatus::InvalidProject && expected == "InvalidProject") ||
        (status == DescriptorReadStatus::UnsupportedVersion && expected == "UnsupportedVersion"))
    {
        return 0;
    }
    return 1;
}
