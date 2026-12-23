#include <ludus/runtime/render_callbacks/session.hpp>

#include <cstdio>

namespace ludus::runtime::render_callbacks
{
namespace
{
constexpr int EXIT_FINISHED = 0;
constexpr int EXIT_REJECTED = 3;
constexpr uint32 DECIMAL = 10;
constexpr uint32 NIBBLE_BITS = 4;
constexpr uint32 NIBBLE_MASK = 15;
/// Digits of the largest uint64.
constexpr usize MAX_DECIMAL_DIGITS = 20;

/// Buffered ASCII writer for the one report line.
class Report final
{
public:
    void Add(std::string_view text) noexcept
    {
        mHasFailed = mHasFailed == true || std::fwrite(text.data(), 1, text.size(), stdout) != text.size();
    }

    void AddNumber(uint64 value) noexcept
    {
        foundation::StaticArray<char, MAX_DECIMAL_DIGITS> digits{};
        usize first = MAX_DECIMAL_DIGITS;
        do
        {
            digits[--first] = static_cast<char>('0' + value % DECIMAL);
            value /= DECIMAL;
        } while (value != 0);
        Add({digits.GetData() + first, MAX_DECIMAL_DIGITS - first});
    }

    void AddHex(BorrowedView<const uint8> bytes) noexcept
    {
        constexpr std::string_view DIGITS = "0123456789abcdef";
        for (const uint8 byte : bytes)
        {
            const char pair[] = {DIGITS[byte >> NIBBLE_BITS], DIGITS[byte & NIBBLE_MASK]};
            Add({pair, sizeof(pair)});
        }
    }

    [[nodiscard]] bool Finish() noexcept
    {
        Add("\n");
        return std::fflush(stdout) == 0 && mHasFailed == false;
    }

private:
    bool mHasFailed = false;
};

/// Player diagnostics are optional, so the replay drops them.
class SilentSink final : public TraceSink
{
public:
    void Write(const TraceRecord&) noexcept override {}
};
} // namespace

int RunStaticReplay(const Registry& registry, const SessionPlan& plan) noexcept
{
    SilentSink sink;
    StaticExecutor executor(registry, sink);
    // One replay runs per process. Static storage keeps the value tables off the stack.
    static Session session;
    if (session.Activate(plan, executor) != SessionStatus::Idle || session.RequestReplay() == false ||
        session.Advance() != SessionStatus::Idle)
    {
        return EXIT_REJECTED;
    }
    Report report;
    report.Add("{\"schema\":1,\"digest\":\"");
    report.Add({registry.Digest, DIGEST_BYTES});
    report.Add("\",\"evaluations\":");
    report.AddNumber(session.GetEvaluationCount());
    report.Add(",\"operations\":[");
    for (uint32 operation = 0; operation < plan.Operations.GetSize(); ++operation)
    {
        report.Add(operation == 0 ? "" : ",");
        report.AddNumber(static_cast<uint64>(session.GetOperationState(operation)));
    }
    report.Add("],\"values\":[");
    for (uint32 slot = 0; slot < plan.Slots.GetSize(); ++slot)
    {
        report.Add(slot == 0 ? "\"" : ",\"");
        report.AddHex(session.GetValue(slot));
        report.Add("\"");
    }
    report.Add("]}");
    const bool isWritten = report.Finish();
    session.Retire();
    return isWritten == true ? EXIT_FINISHED : EXIT_REJECTED;
}
} // namespace ludus::runtime::render_callbacks
