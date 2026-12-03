#include <ludus/content/content.h>

#include "test_files.hpp"

#include <catch2/catch_test_macros.hpp>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>

#include <unistd.h>

using namespace ludus::content;
namespace
{
struct Fixture final
{
    char Path[64] = "/tmp/ludus-content-native-XXXXXX";
    Fixture()
    {
        REQUIRE(::mkdtemp(Path) != nullptr);
        Write("data", "abc");
        Write("empty", "");
    }
    ~Fixture()
    {
        (void)ludus::test_support::RemoveTree(Path);
    }
    [[nodiscard]] std::string GetPath(std::string_view name) const
    {
        std::string path(Path);
        path += '/';
        path += name;
        return path;
    }
    void Write(const char* name, std::string_view data)
    {
        REQUIRE(name != nullptr);
        const std::span<const uint8> bytes(reinterpret_cast<const uint8*>(data.data()), data.size());
        REQUIRE(ludus::test_support::WriteFile(GetPath(name), bytes) == true);
    }
};
} // namespace
TEST_CASE("Native Content reads preserve capped failures and accept empty data")
{
    Fixture fixture;
    Bytes output;
    REQUIRE(output.Resize(1));
    output.Data()[0] = 'z';
    REQUIRE(ReadFile(fixture.Path, "data", 2, output) == Status::Limit);
    REQUIRE(output.Data().size() == 1);
    REQUIRE(output.Data()[0] == 'z');
    REQUIRE(ReadFile(fixture.Path, "missing/data", 3, output) == Status::NotFound);
    REQUIRE(output.Data()[0] == 'z');
    REQUIRE(ReadFile(fixture.Path, "../escape", 3, output) == Status::Invalid);
    REQUIRE(output.Data()[0] == 'z');
    REQUIRE(ReadFile(fixture.Path, "data", 3, output) == Status::Ok);
    REQUIRE(output.String() == "abc");
    REQUIRE(ReadFile(fixture.Path, "empty", 0, output) == Status::Ok);
    REQUIRE(output.Data().empty());
    FileReader empty;
    REQUIRE(empty.Open(fixture.Path, "empty") == Status::Ok);
    usize count = 99;
    uint8 bytes[1]{};
    REQUIRE(empty.Read(bytes, count) == Status::Ok);
    REQUIRE(count == 0);
    REQUIRE(empty.Seek(-1, true) == Status::Invalid);
}
TEST_CASE("Native Content readers retain replaced revisions and map in-place changes to conflicts")
{
    Fixture fixture;
    FileReader reader, clone, current;
    REQUIRE(reader.Open(fixture.Path, "data") == Status::Ok);
    REQUIRE(reader.Seek(1, false) == Status::Ok);
    REQUIRE(reader.Clone(clone) == Status::Ok);
    fixture.Write("replacement", "NEW!");
    REQUIRE(std::rename(fixture.GetPath("replacement").c_str(), fixture.GetPath("data").c_str()) == 0);
    uint8 bytes[4]{};
    usize count = 0;
    REQUIRE(reader.Read(bytes, count) == Status::Ok);
    REQUIRE(count == 2);
    REQUIRE(bytes[0] == 'b');
    REQUIRE(clone.Read(bytes, count) == Status::Ok);
    REQUIRE(count == 3);
    REQUIRE(bytes[0] == 'a');
    REQUIRE(current.Open(fixture.Path, "data") == Status::Ok);
    REQUIRE(current.Size() == 4);
    fixture.Write("data", "changed in place");
    REQUIRE(current.Read(bytes, count) == Status::Conflict);
    REQUIRE(count == 0);
}
