#include "internal/source_elements.h"

namespace ludus::content::environment_pack
{
bool ReadFiles(SourceReader& inoutReader,
               parsing::JsonValue root,
               const char* member,
               std::string_view suffix,
               usize maximum,
               foundation::Array<content::ResourcePath>& outPaths) noexcept
{
    FindingCollector& findings = inoutReader.GetFindings();
    const auto read = [&](parsing::JsonValue element, std::string_view path) noexcept {
        content::ResourcePath file{};
        std::string_view text;
        if (element.String(text) == false || content::ValidPath(text) == false || text.ends_with(suffix) == false ||
            file.Set(text) == false)
        {
            inoutReader.Malformed({path},
                                  {"Expected a contained relative path ending in ", suffix, "."},
                                  {"Write the file's path below this file's directory with '/' separators."});
            return false;
        }
        return TryAppend(outPaths, file, findings);
    };
    return ReadElements(inoutReader, root, {}, member, false, maximum, read) == true &&
           AreUnique(
               outPaths,
               member,
               [](const content::ResourcePath& value) noexcept { return value.View(); },
               findings) == true;
}
} // namespace ludus::content::environment_pack
