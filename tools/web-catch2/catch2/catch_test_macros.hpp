#pragma once
// Exception-free stand-in for the Catch2 macros that natively tested sources use. Browser presets cannot build Catch2
// test targets, so tools/web-render-variables-probe and tools/web-edge-parity-probe compile the native test sources
// unchanged against this header. It shadows <catch2/catch_test_macros.hpp> for those probes only; native tests use
// Catch2 itself.
//
// Differences from Catch2: a failed REQUIRE or a FAIL ends the process with a failure status instead of unwinding to
// the next test case; SKIP returns from the enclosing function, so it may not be expected to unwind from a helper;
// CAPTURE evaluates its operands and prints nothing; SECTIONs may not nest; and test case tags are ignored.

#include <ludus/foundation/base/core.h>

#include <concepts>

namespace ludus::web_test
{
/// One TEST_CASE. Registration objects have static storage duration and link themselves in declaration order.
class TestCase
{
public:
    TestCase(const char* name, void (*run)()) noexcept;

    const char* Name;
    void (*Run)();
    TestCase* NextOrNull = nullptr;
};

/// Counts one evaluated assertion and returns whether it held.
[[nodiscard]] bool CountAssertion(bool hasPassed) noexcept;

/// Records a failed assertion and prints its location and expression.
void ReportFailure(const char* file, foundation::int32 line, const char* expression) noexcept;

/// Reports a failed REQUIRE and ends the process with a failure status.
[[noreturn]] void ReportFatalFailure(const char* file, foundation::int32 line, const char* expression) noexcept;

/// Discards the values that Catch2 would print with a later failure.
template <typename... Values>
void IgnoreCaptures(const Values&...) noexcept
{
}

/// Reports that the current test case does not apply to this platform.
void ReportSkip(const char* reason) noexcept;

/// Whether this run of the test case executes the section. The case runs once for each of its sections.
[[nodiscard]] bool EnterSection(const char* name) noexcept;

/// Prints one WARN message, ending the line when the full expression ends.
class Message
{
public:
    Message() noexcept;
    ~Message();
    Message(const Message&) = delete;
    Message& operator=(const Message&) = delete;

    const Message& operator<<(const char* text) const noexcept;

    template <std::unsigned_integral Value>
    const Message& operator<<(Value value) const noexcept
    {
        writeNumber(value);
        return *this;
    }

private:
    static void writeNumber(foundation::uint64 value) noexcept;
};
} // namespace ludus::web_test

#define LUDUS_WEB_TEST_JOIN_EXPANDED(left, right) left##right
#define LUDUS_WEB_TEST_JOIN(left, right) LUDUS_WEB_TEST_JOIN_EXPANDED(left, right)

#define TEST_CASE(name, ...)                                                                                           \
    static void LUDUS_WEB_TEST_JOIN(RunTestCase, __LINE__)();                                                          \
    static ludus::web_test::TestCase LUDUS_WEB_TEST_JOIN(TEST_CASE_,                                                   \
                                                         __LINE__)(name, LUDUS_WEB_TEST_JOIN(RunTestCase, __LINE__));  \
    static void LUDUS_WEB_TEST_JOIN(RunTestCase, __LINE__)()

#define CHECK(...)                                                                                                     \
    do                                                                                                                 \
    {                                                                                                                  \
        if (ludus::web_test::CountAssertion(static_cast<bool>(__VA_ARGS__)) == false)                                  \
        {                                                                                                              \
            ludus::web_test::ReportFailure(__FILE__, __LINE__, #__VA_ARGS__);                                          \
        }                                                                                                              \
    } while (false)

#define REQUIRE(...)                                                                                                   \
    do                                                                                                                 \
    {                                                                                                                  \
        if (ludus::web_test::CountAssertion(static_cast<bool>(__VA_ARGS__)) == false)                                  \
        {                                                                                                              \
            ludus::web_test::ReportFatalFailure(__FILE__, __LINE__, #__VA_ARGS__);                                     \
        }                                                                                                              \
    } while (false)

#define FAIL(reason) ludus::web_test::ReportFatalFailure(__FILE__, __LINE__, reason)

#define SECTION(name) if (ludus::web_test::EnterSection(name) == true)

#define CAPTURE(...) ludus::web_test::IgnoreCaptures(__VA_ARGS__)

#define SKIP(reason)                                                                                                   \
    do                                                                                                                 \
    {                                                                                                                  \
        ludus::web_test::ReportSkip(reason);                                                                           \
        return;                                                                                                        \
    } while (false)

#define WARN(...) static_cast<void>(ludus::web_test::Message() << __VA_ARGS__)
