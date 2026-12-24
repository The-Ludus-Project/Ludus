#include <ludus/runtime/render_callbacks/callback.hpp>
#include <ludus/runtime/render_callbacks/registry.hpp>

namespace ludus::runtime::render_callbacks
{
namespace
{
template <usize Capacity>
void AssignPrefix(foundation::StaticString<Capacity>& outText, std::string_view value) noexcept
{
    (void)outText.TryAssign(value.substr(0, Capacity));
}

std::string_view GetFileView(const char* fileOrNull) noexcept
{
    return fileOrNull == nullptr ? std::string_view{} : std::string_view{fileOrNull};
}
} // namespace

Status Succeed() noexcept
{
    return {};
}

Status Fail(Outcome code, std::string_view message, const char* file, uint32 line) noexcept
{
    Status status;
    status.Code = code == Outcome::Ready ? Outcome::Failed : code;
    AssignPrefix(status.Message, message);
    AssignPrefix(status.File, GetFileView(file));
    status.Line = line;
    return status;
}

Trace::Trace(TraceSink& inoutSink) noexcept : mSinkOrNull(&inoutSink) {}

void Trace::write(const TraceRecord& record) noexcept
{
    if (mCount == MAX_TRACE_RECORDS)
    {
        ++mDropped;
        return;
    }
    ++mCount;
    mSinkOrNull->Write(record);
}

void Trace::Report(std::string_view label, float64 value, const char* file, uint32 line) noexcept
{
    if (mSinkOrNull == nullptr)
    {
        return;
    }
    TraceRecord record;
    AssignPrefix(record.Label, label);
    record.Value = value;
    record.HasValue = true;
    AssignPrefix(record.File, GetFileView(file));
    record.Line = line;
    write(record);
}

void Trace::Print(std::string_view message, const char* file, uint32 line) noexcept
{
    if (mSinkOrNull == nullptr)
    {
        return;
    }
    TraceRecord record;
    AssignPrefix(record.Label, message);
    AssignPrefix(record.File, GetFileView(file));
    record.Line = line;
    write(record);
}

Status Evaluate(const Registry& registry,
                uint32 operation,
                const Event& event,
                BorrowedView<const uint8> inputs,
                BorrowedView<uint8> outOutputs,
                Trace& inoutTrace) noexcept
{
    if (registry.Entries.IsValid() == false || operation >= registry.Entries.GetSize())
    {
        return Fail(Outcome::Failed, "Unknown operation. Build the callbacks again.");
    }
    const RegistryEntry& entry = registry.Entries[operation];
    if (entry.FunctionOrNull == nullptr)
    {
        return Fail(Outcome::Failed, "This operation has no C++ callback in this program.");
    }
    if (inputs.GetSize() != entry.InputBytes || outOutputs.GetSize() != entry.OutputBytes)
    {
        return Fail(Outcome::Failed, "The value layout changed. Build the callbacks again.");
    }
    return entry.FunctionOrNull(event, inputs, outOutputs, inoutTrace);
}
} // namespace ludus::runtime::render_callbacks
