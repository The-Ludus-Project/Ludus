// Runs the test cases of a Wasm probe that compiles native test sources against catch2/ beside this file, and prints
// one LUDUS_WEB_TEST_RESULT line.
#include <catch2/catch_test_macros.hpp>

#include <cinttypes>
#include <cstdio>
#include <cstdlib>

namespace ludus::web_test
{
namespace
{
TestCase* FirstOrNull = nullptr;
TestCase* LastOrNull = nullptr;
foundation::uint32 AssertionCount = 0;
foundation::uint32 FailureCount = 0;
bool IsSkipped = false;
/// Sections met so far in this run of the test case, and the one it executes.
foundation::uint32 SectionsMet = 0;
foundation::uint32 SelectedSection = 0;
} // namespace

TestCase::TestCase(const char* name, void (*run)()) noexcept : Name(name), Run(run)
{
    if (LastOrNull == nullptr)
    {
        FirstOrNull = this;
    }
    else
    {
        LastOrNull->NextOrNull = this;
    }
    LastOrNull = this;
}

bool CountAssertion(bool hasPassed) noexcept
{
    ++AssertionCount;
    return hasPassed;
}

void ReportFailure(const char* file, foundation::int32 line, const char* expression) noexcept
{
    ++FailureCount;
    std::printf("%s:%" PRId32 ": FAILED: %s\n", file, line, expression);
}

void ReportFatalFailure(const char* file, foundation::int32 line, const char* expression) noexcept
{
    ReportFailure(file, line, expression);
    std::exit(EXIT_FAILURE);
}

void ReportSkip(const char* reason) noexcept
{
    IsSkipped = true;
    std::printf("SKIPPED: %s\n", reason);
}

bool EnterSection(const char* name) noexcept
{
    const bool isSelected = SectionsMet == SelectedSection;
    ++SectionsMet;
    if (isSelected == true)
    {
        std::printf("  SECTION: %s\n", name);
    }
    return isSelected;
}

Message::Message() noexcept
{
    std::fputs("WARN: ", stdout);
}

Message::~Message()
{
    std::fputs("\n", stdout);
}

const Message& Message::operator<<(const char* text) const noexcept
{
    std::fputs(text, stdout);
    return *this;
}

void Message::writeNumber(foundation::uint64 value) noexcept
{
    std::printf("%" PRIu64, value);
}

namespace
{
/// Runs every registered test case and returns whether all assertions passed.
bool RunTestCases() noexcept
{
    foundation::uint32 passed = 0;
    foundation::uint32 failed = 0;
    foundation::uint32 skipped = 0;
    for (const TestCase* testOrNull = FirstOrNull; testOrNull != nullptr; testOrNull = testOrNull->NextOrNull)
    {
        const foundation::uint32 failuresBefore = FailureCount;
        IsSkipped = false;
        std::printf("RUN: %s\n", testOrNull->Name);
        SelectedSection = 0;
        do
        {
            SectionsMet = 0;
            testOrNull->Run();
            ++SelectedSection;
        } while (SelectedSection < SectionsMet);
        if (FailureCount != failuresBefore)
        {
            ++failed;
        }
        else if (IsSkipped == true)
        {
            ++skipped;
        }
        else
        {
            ++passed;
        }
    }
    std::printf("LUDUS_WEB_TEST_RESULT passed=%" PRIu32 " failed=%" PRIu32 " skipped=%" PRIu32 " assertions=%" PRIu32
                "\n",
                passed,
                failed,
                skipped,
                AssertionCount);
    return failed == 0 && passed > 0;
}
} // namespace
} // namespace ludus::web_test

int main()
{
    return ludus::web_test::RunTestCases() == true ? EXIT_SUCCESS : EXIT_FAILURE;
}
