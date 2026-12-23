// Runs the RV1 and RV2 render variable tests in Wasm. The test sources are the native ones; see catch2/ beside this
// file and docs/development/render-graph-authoring.md#schedule-operations-from-changes-and-render-events.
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
foundation::uint32 FailureCount = 0;
bool IsSkipped = false;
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
        testOrNull->Run();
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
    std::printf("LUDUS_WEB_RENDER_VARIABLES_RESULT passed=%" PRIu32 " failed=%" PRIu32 " skipped=%" PRIu32 "\n",
                passed,
                failed,
                skipped);
    return failed == 0 && passed > 0;
}
} // namespace
} // namespace ludus::web_test

int main()
{
    return ludus::web_test::RunTestCases() == true ? EXIT_SUCCESS : EXIT_FAILURE;
}
