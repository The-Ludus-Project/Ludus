#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/runtime/render_scripts/host.hpp>
#include <ludus/runtime/render_variables/schedule.hpp>

#include <cstdio>
#include <limits>

namespace
{
using namespace ludus::foundation;
using namespace ludus::runtime::render_scripts;
constexpr logging::LogCategory CATEGORY{"RenderScripts"};
constexpr Instance LIVE{1, 2, 3, 1, 0};
constexpr Instance CAPTURE{1, 2, 3, 1, 17};
constexpr Instance RELOAD{1, 2, 3, 2, 0};
constexpr usize FIXTURE_BYTES = 8192;
constexpr usize TRACE_FIELDS = 13;
constexpr Kind GAIN[] = {Kind::Float32};

struct Fixture
{
    StaticArray<uint8, FIXTURE_BYTES> Code{};
    BorrowedView<const uint8> Read(const char* name) noexcept
    {
        std::FILE* fileOrNull = std::fopen(name, "rb");
        LUDUS_REQUIRE(fileOrNull != nullptr);
        const usize size = std::fread(Code.GetData(), 1, Code.GetSize(), fileOrNull);
        LUDUS_REQUIRE(std::fclose(fileOrNull) == 0 && size > 0 && size < Code.GetSize());
        return {Code.GetData(), size};
    }
};

Status Trace(const Event& event, Commands& inoutCommands) noexcept
{
    (void)inoutCommands.Report(static_cast<uint8>(event.Trigger));
    (void)inoutCommands.Report(event.Owner.Generation);
    (void)inoutCommands.Report(event.Revision);
    (void)inoutCommands.Report(event.Frame);
    (void)inoutCommands.Report(event.View);
    (void)inoutCommands.Report(event.Render);
    (void)inoutCommands.Report(event.Sample);
    (void)inoutCommands.Report(event.Owner.Capture);
    (void)inoutCommands.Report(event.Delta);
    (void)inoutCommands.Report(event.SimulationDelta);
    (void)inoutCommands.Report(event.Request);
    (void)inoutCommands.Report(event.Epoch);
    return inoutCommands.Report(event.Trigger == Phase::ResultsReady ? event.Result : -1);
}

// Mirrors the "results" Luau fixture: the typed values, the originating render and the private state.
Status ReadResults(const Event& event, Commands& inoutCommands) noexcept
{
    (void)inoutCommands.Report(static_cast<float64>(event.Results.GetSize()));
    for (const float64 value : event.Results)
    {
        (void)inoutCommands.Report(value);
    }
    (void)inoutCommands.Report(event.Frame);
    (void)inoutCommands.Report(event.Render);
    (void)inoutCommands.Report(event.Revision);
    (void)inoutCommands.Report(event.Request);
    (void)inoutCommands.Report(event.State);
    return inoutCommands.SetState(event.State + 1);
}

Status Meter(const Event& event, Commands& inoutCommands) noexcept
{
    (void)inoutCommands.SetState(event.State + 1);
    return inoutCommands.Write(1, Kind::Float32, event.View + event.State + event.Frame);
}

Status RejectWrite(const Event&, Commands& inoutCommands) noexcept
{
    (void)inoutCommands.Report(1);
    (void)inoutCommands.Write(2, Kind::Float32, 1);
    return Status::Committed;
}

Status RejectLayout(const Event&, Commands& inoutCommands) noexcept
{
    return inoutCommands.Write(1, Kind::UInt32, 1);
}

Status RejectValue(const Event&, Commands& inoutCommands) noexcept
{
    return inoutCommands.Write(1, Kind::Float32, 1e100);
}

void Compare(const Batch& left, const Batch& right) noexcept
{
    LUDUS_REQUIRE(left.GetSize() == right.GetSize());
    for (usize i = 0; i < left.GetSize(); ++i)
    {
        LUDUS_REQUIRE(left[i] == right[i]);
    }
}

// The test graph consumes the last staged command as Main/map.exposure.
// A repeated band reads the same frozen value without replaying diagnostic effects.
struct Presentation
{
    Host Native;
    Host Luau;
    Batch Expected;
    Batch Actual;
    Instance Owner;
    float64 Exposure = 1;

    void Activate(Instance owner) noexcept
    {
        Owner = owner;
        Fixture trace;
        Fixture meter;
        const Program native[] = {{Phase::Observe, {}, Trace, {}}, {Phase::BeforeRender, GAIN, Meter, {}}};
        const Program luau[] = {{Phase::Observe, {}, nullptr, trace.Read("trace")},
                                {Phase::BeforeRender, GAIN, nullptr, meter.Read("meter1")}};
        LUDUS_REQUIRE(Native.Apply(owner, native, {}, Expected) == Status::Committed);
        LUDUS_REQUIRE(Luau.Apply(owner, luau, {}, Actual) == Status::Committed);
        Compare(Expected, Actual);
        LUDUS_REQUIRE(Actual.GetSize() == TRACE_FIELDS && Actual[0].Value == 0);
        LUDUS_REQUIRE(Native.GetLiveBytes() == 0 && Luau.GetLiveBytes() != 0);
    }

    void Send(Event event, Status expected = Status::Committed) noexcept
    {
        event.Owner = Owner;
        LUDUS_REQUIRE(Native.Dispatch(event, Expected) == expected);
        LUDUS_REQUIRE(Luau.Dispatch(event, Actual) == expected);
        Compare(Expected, Actual);
        if (expected == Status::Committed)
        {
            LUDUS_REQUIRE(Actual.GetSize() >= TRACE_FIELDS && Actual[0].Value == static_cast<uint8>(event.Trigger));
        }
        if ((expected == Status::Committed || expected == Status::Reused) && event.Trigger == Phase::BeforeRender)
        {
            LUDUS_REQUIRE(Actual.GetSize() == TRACE_FIELDS + 1);
            const Command& command = Actual[TRACE_FIELDS];
            LUDUS_REQUIRE(command.Attachment == 1 && command.Port == 1 && command.Type == Kind::Float32);
            Exposure = command.Value;
        }
    }

    void Retire() noexcept
    {
        LUDUS_REQUIRE(Native.Retire(Owner, Expected) == Status::Committed);
        LUDUS_REQUIRE(Luau.Retire(Owner, Actual) == Status::Committed);
        Compare(Expected, Actual);
        LUDUS_REQUIRE(Actual[0].Value == static_cast<uint8>(Phase::Retired));
        LUDUS_REQUIRE(Luau.GetLiveBytes() == 0);
        LUDUS_REQUIRE(Luau.Retire(Owner, Actual) == Status::Stale);
    }
};

void ExerciseLoop() noexcept
{
    Presentation live;
    live.Activate(LIVE);
    const Event inputs{ .Trigger = Phase::InputsChanged, .Revision = 8 };
    live.Send(inputs);
    live.Send(inputs, Status::Ignored);
    const Event frame{ .Trigger = Phase::HostFrame, .Frame = 1, .Delta = 10, .SimulationDelta = 0 };
    live.Send(frame);
    LUDUS_REQUIRE(live.Actual[2].Value == 8 && live.Actual[8].Value == 0.25 && live.Actual[9].Value == 0);
    live.Send(frame, Status::Ignored);
    Event render{ .Trigger = Phase::BeforeRender, .Frame = 1, .View = 1, .Render = 1, .Epoch = 7 };
    live.Send(render);
    LUDUS_REQUIRE(live.Exposure == 2);
    live.Send(render, Status::Reused);
    LUDUS_REQUIRE(live.Exposure == 2);
    Event second = render;
    second.View = 2;
    live.Send(second);
    LUDUS_REQUIRE(live.Exposure == 3);
    live.Send(render, Status::Reused);
    LUDUS_REQUIRE(live.Exposure == 2);
    render.Trigger = Phase::Submitted;
    render.Request = 5;
    render.Result = 99;
    live.Send(render);
    LUDUS_REQUIRE(live.Actual[12].Value == -1);
    live.Send(render, Status::Ignored);
    render.Trigger = Phase::AccumulationComplete;
    live.Send(render);
    live.Send(render, Status::Ignored);

    Presentation capture;
    capture.Activate(CAPTURE);
    capture.Send(frame);
    capture.Send({ .Trigger = Phase::HostFrame, .Frame = 2 }, Status::Ignored);
    Event sample{ .Trigger = Phase::BeforeRender, .Frame = 1, .View = 1, .Render = 1, .Sample = 11 };
    capture.Send(sample);
    LUDUS_REQUIRE(capture.Exposure == 2 && capture.Actual[6].Value == 11 && capture.Actual[7].Value == 17);
    sample.Trigger = Phase::Submitted;
    sample.Request = 5;
    capture.Send(sample);
    capture.Retire();
    sample.Trigger = Phase::ResultsReady;
    capture.Send(sample, Status::Stale);

    live.Send({ .Trigger = Phase::HostFrame, .Frame = 2, .SimulationDelta = 0.01 });
    live.Send(second, Status::Reused);
    LUDUS_REQUIRE(live.Actual[3].Value == 1 && live.Exposure == 3);
    ++second.Sample;
    live.Send(second, Status::Stale);
    live.Send({ .Trigger = Phase::Submitted, .Frame = 2, .View = 2, .Render = 2 }, Status::Stale);
    live.Send({ .Trigger = Phase::BeforeRender, .Frame = 2, .View = 1, .Render = 2 });
    LUDUS_REQUIRE(live.Exposure == 4 && live.Actual[9].Value == 0.01);
    live.Send({ .Trigger = Phase::Submitted, .Frame = 2, .View = 1, .Render = 2, .Request = 6 }, Status::Capacity);
    render.Trigger = Phase::ResultsReady;
    live.Send(render);
    LUDUS_REQUIRE(live.Actual[3].Value == 1 && live.Actual[12].Value == 99);
    live.Send(render, Status::Stale);
    live.Send({ .Trigger = Phase::Submitted, .Frame = 2, .View = 1, .Render = 2, .Request = 6 });
    live.Retire();
}

// RS3 delivery: a typed result names its originating frame, render and captured revision, arrives once,
// never writes into live state after an input edit and releases its request on every outcome.
void CheckResults() noexcept
{
    constexpr uint32 FIRST_REVISION = 7;
    constexpr uint32 EDITED_REVISION = 8;
    constexpr uint32 FRAME = 41;
    constexpr usize HEADER = 1;
    constexpr usize TRAILER = 5;
    constexpr float64 VALUES[] = {1.5, -2, 0.25};
    constexpr usize VALUE_COUNT = sizeof(VALUES) / sizeof(VALUES[0]);
    Host native;
    Host luau;
    Batch expected;
    Batch actual;
    Fixture fixture;
    const Program nativeProgram[] = {{Phase::ResultsReady, {}, ReadResults, {}}};
    const Program luauProgram[] = {{Phase::ResultsReady, {}, nullptr, fixture.Read("results")}};
    LUDUS_REQUIRE(native.Apply(LIVE, nativeProgram, {}, expected) == Status::Committed);
    LUDUS_REQUIRE(luau.Apply(LIVE, luauProgram, {}, actual) == Status::Committed);
    const auto send = [&](Event event, Status status) noexcept {
        event.Owner = LIVE;
        LUDUS_REQUIRE(native.Dispatch(event, expected) == status);
        LUDUS_REQUIRE(luau.Dispatch(event, actual) == status);
        Compare(expected, actual);
    };
    const auto cancel = [&](Event event, Status status) noexcept {
        event.Owner = LIVE;
        LUDUS_REQUIRE(native.Cancel(event) == status);
        LUDUS_REQUIRE(luau.Cancel(event) == status);
    };
    const auto render = [&](uint32 frame, uint32 serial, uint32 request) noexcept {
        send({ .Trigger = Phase::HostFrame, .Frame = frame }, Status::Committed);
        send({ .Trigger = Phase::BeforeRender, .Frame = frame, .View = 1, .Render = serial }, Status::Committed);
        send({ .Trigger = Phase::Submitted, .Frame = frame, .View = 1, .Render = serial, .Request = request },
             Status::Committed);
        return Event{ .Trigger = Phase::ResultsReady, .Frame = frame, .View = 1, .Render = serial, .Request = request };
    };
    send({ .Trigger = Phase::InputsChanged, .Revision = FIRST_REVISION }, Status::Committed);

    // Frame 41's copy completes after frame 42 was prepared and submitted; it still names frame 41.
    Event first = render(FRAME, 1, 1);
    send({ .Trigger = Phase::HostFrame, .Frame = FRAME + 1 }, Status::Committed);
    send({ .Trigger = Phase::BeforeRender, .Frame = FRAME + 1, .View = 1, .Render = 2 }, Status::Committed);
    send({ .Trigger = Phase::Submitted, .Frame = FRAME + 1, .View = 1, .Render = 2 }, Status::Committed);
    first.Results = {VALUES, VALUE_COUNT};
    send(first, Status::Committed);
    LUDUS_REQUIRE(actual.GetSize() == HEADER + VALUE_COUNT + TRAILER && actual[0].Value == VALUE_COUNT);
    for (usize i = 0; i < VALUE_COUNT; ++i)
    {
        LUDUS_REQUIRE(actual[HEADER + i].Value == VALUES[i]);
    }
    const usize trailer = HEADER + VALUE_COUNT;
    LUDUS_REQUIRE(actual[trailer].Value == FRAME && actual[trailer + 1].Value == 1);
    LUDUS_REQUIRE(actual[trailer + 2].Value == FIRST_REVISION && actual[trailer + 3].Value == 1);
    LUDUS_REQUIRE(actual[trailer + 4].Value == 0);
    // Exactly one delivery.
    send(first, Status::Stale);
    LUDUS_REQUIRE(actual.GetSize() == HEADER + VALUE_COUNT + TRAILER);

    // A light edit between submission and copy: compare against revision 7 only and keep live state.
    Event edited = render(FRAME + 2, 3, 2);
    send({ .Trigger = Phase::InputsChanged, .Revision = EDITED_REVISION }, Status::Committed);
    edited.Results = {VALUES, 1};
    send(edited, Status::Previous);
    LUDUS_REQUIRE(actual[HEADER + 1 + 2].Value == FIRST_REVISION && actual[HEADER + 1 + 4].Value == 1);
    send(edited, Status::Stale);

    // A failed or cancelled copy releases the request; a late completion cannot publish.
    const Event cancelled = render(FRAME + 3, 4, 3);
    cancel(cancelled, Status::Committed);
    cancel(cancelled, Status::Stale);
    send(cancelled, Status::Stale);

    // Bounded, finite values. A rejected delivery still releases its request.
    StaticArray<float64, MAX_RESULTS + 1> many{};
    Event oversized = render(FRAME + 4, 5, 4);
    oversized.Results = {many.GetData(), many.GetSize()};
    send(oversized, Status::InvalidValue);
    const float64 notFinite[] = {std::numeric_limits<float64>::quiet_NaN()};
    Event invalid = render(FRAME + 5, 6, 5);
    invalid.Results = notFinite;
    send(invalid, Status::InvalidValue);
    send(invalid, Status::Stale);

    // Only the first delivery advanced the private state.
    Event last = render(FRAME + 6, 7, 6);
    last.Results = {VALUES, 1};
    send(last, Status::Committed);
    LUDUS_REQUIRE(actual[HEADER + 1 + 2].Value == EDITED_REVISION && actual[HEADER + 1 + 4].Value == 1);
    LUDUS_REQUIRE(native.Retire(LIVE, expected) == Status::Committed);
    LUDUS_REQUIRE(luau.Retire(LIVE, actual) == Status::Committed);
    cancel(last, Status::Stale);
}

void CheckFailure(const char* name, Status failure, Callback nativeOrNull = nullptr, Limits limits = {}) noexcept
{
    Host host;
    Batch batch;
    Fixture fixture;
    const Program candidate[] = {{Phase::Activated, {}, Trace, {}},
                                 {Phase::Activated, GAIN, nullptr, fixture.Read(name)}};
    LUDUS_REQUIRE(batch.TryAdd({0, 0, Kind::Message, 42}) == true);
    LUDUS_REQUIRE(host.Apply(LIVE, candidate, limits, batch) == failure);
    LUDUS_REQUIRE(host.GetLiveBytes() == 0 && batch.GetSize() == 1 && batch[0].Value == 42);
    if (nativeOrNull != nullptr)
    {
        const Program native[] = {candidate[0], {Phase::Activated, GAIN, nativeOrNull, {}}};
        LUDUS_REQUIRE(host.Apply(LIVE, native, limits, batch) == failure);
        LUDUS_REQUIRE(batch.GetSize() == 1 && batch[0].Value == 42);
    }
}

void CheckRollback() noexcept
{
    Host host;
    Fixture meter;
    Fixture conditional;
    const Program programs[] = {
        {Phase::BeforeRender, GAIN, nullptr, meter.Read("meter1")},
        {Phase::BeforeRender, GAIN, nullptr, conditional.Read("conditional")},
    };
    Batch batch;
    LUDUS_REQUIRE(host.Apply(LIVE, programs, {}, batch) == Status::Committed);
    const Event frame{ .Owner = LIVE, .Trigger = Phase::HostFrame, .Frame = 1 };
    LUDUS_REQUIRE(host.Dispatch(frame, batch) == Status::Committed);
    Event render{ .Owner = LIVE, .Trigger = Phase::BeforeRender, .Frame = 1, .View = 1, .Render = 1 };
    LUDUS_REQUIRE(host.Dispatch(render, batch) == Status::Denied && batch.IsEmpty() == true);
    render.Render = 2;
    LUDUS_REQUIRE(host.Dispatch(render, batch) == Status::Committed);
    // Neither private scalar from the rejected render advanced.
    LUDUS_REQUIRE(batch.GetSize() == 2 && batch[0].Value == 2 && batch[1].Value == 0);
    LUDUS_REQUIRE(host.Retire(LIVE, batch) == Status::Committed);
}

void CheckOrder() noexcept
{
    constexpr Kind INPUTS[] = {Kind::Float32, Kind::UInt32};
    Host host;
    Fixture fixture;
    const Program programs[] = {
        {Phase::HostFrame, INPUTS, nullptr, fixture.Read("ordered")},
        {Phase::HostFrame, GAIN, Meter, {}},
    };
    Batch batch;
    LUDUS_REQUIRE(host.Apply(LIVE, programs, {}, batch) == Status::Committed);
    LUDUS_REQUIRE(host.Dispatch(
                      {
                          .Owner = LIVE,
                          .Trigger = Phase::HostFrame,
                          .Frame = 1,
                      },
                      batch) == Status::Committed);
    LUDUS_REQUIRE(batch.GetSize() == 3);
    LUDUS_REQUIRE((batch[0] == Command{0, 1, Kind::Float32, 0.5}));
    LUDUS_REQUIRE((batch[1] == Command{0, 2, Kind::UInt32, 7}));
    LUDUS_REQUIRE((batch[2] == Command{1, 1, Kind::Float32, 1}));
    LUDUS_REQUIRE(host.Retire(LIVE, batch) == Status::Committed);
}

void CheckReplacement() noexcept
{
    Host host;
    Batch batch;
    Fixture fixture;
    const Program first[] = {{Phase::BeforeRender, GAIN, nullptr, fixture.Read("meter1")}};
    LUDUS_REQUIRE(host.Apply(LIVE, first, {}, batch) == Status::Committed);
    Event frame{ .Owner = LIVE, .Trigger = Phase::HostFrame, .Frame = 1 };
    LUDUS_REQUIRE(host.Dispatch(frame, batch) == Status::Committed);
    Event render{ .Owner = LIVE, .Trigger = Phase::BeforeRender, .Frame = 1, .View = 1, .Render = 1 };
    LUDUS_REQUIRE(host.Dispatch(render, batch) == Status::Committed && batch[0].Value == 2);
    const usize bytes = host.GetLiveBytes();
    const Program failed[] = {{Phase::Activated, {}, nullptr, fixture.Read("fault")}};
    LUDUS_REQUIRE(host.Apply(RELOAD, failed, {}, batch) == Status::Fault);
    LUDUS_REQUIRE(host.GetLiveBytes() == bytes && batch[0].Value == 2);
    render.Render = 2;
    LUDUS_REQUIRE(host.Dispatch(render, batch) == Status::Committed && batch[0].Value == 3);
    render.Trigger = Phase::Submitted;
    render.Request = 1;
    LUDUS_REQUIRE(host.Dispatch(render, batch) == Status::Committed);
    // Synchronize only the test driver with the project edit in run.py.
    LUDUS_REQUIRE(std::putchar('1') == '1' && std::fflush(stdout) == 0);
    LUDUS_REQUIRE(std::getchar() == '2');
    const Program replacement[] = {{Phase::BeforeRender, GAIN, nullptr, fixture.Read("meter2")}};
    const uint64 start = time::NowTicks();
    LUDUS_REQUIRE(host.Apply(RELOAD, replacement, {}, batch) == Status::Committed);
    const uint64 applied = time::NowTicks();
    frame.Owner = RELOAD;
    LUDUS_REQUIRE(host.Dispatch(frame, batch) == Status::Committed);
    render.Trigger = Phase::ResultsReady;
    LUDUS_REQUIRE(host.Dispatch(render, batch) == Status::Stale);
    render.Owner = RELOAD;
    render.Trigger = Phase::BeforeRender;
    LUDUS_REQUIRE(host.Dispatch(render, batch) == Status::Committed && batch[0].Value == 4);
    const uint64 completed = time::NowTicks();
    LUDUS_REQUIRE(std::putchar('2') == '2' && std::fflush(stdout) == 0);
    LUDUS_LOG_INFO(CATEGORY, "Warm apply {} ns, first changed exposure {} ns", applied - start, completed - start);
    LUDUS_REQUIRE(host.Apply(LIVE, first, {}, batch) == Status::Stale);
    LUDUS_REQUIRE(host.Retire(RELOAD, batch) == Status::Committed && host.GetLiveBytes() == 0);
}

// RV2 replay: one dependency plan through native callbacks and through Luau bytecode.
// Channels: slit, lamp, power, ratio, label and check. Operations in topological order.
namespace variables = ludus::runtime::variables;
constexpr uint32 SLIT = 0;
constexpr uint32 LAMP = 1;
constexpr uint32 CHANNELS = 6;
constexpr usize STEPS = 4;
constexpr usize MAX_RECORDS = 32;
constexpr StaticArray<variables::Operation, STEPS> SCHEDULE{{
    {variables::Trigger::InputsChanged, 0, 2, 2, 0, 2, 1},
    {variables::Trigger::InputsChanged, 3, 1, 4, 0, 4, 1},
    {variables::Trigger::InputsChanged, 5, 1, 6, 0, 6, 1},
    {variables::Trigger::RunOnce, 7, 1, 8, 0, 8, 1},
}};
constexpr StaticArray<uint32, 9> REFERENCES{{SLIT, LAMP, 2, 2, 3, 3, 4, 2, 5}};
constexpr StaticArray<uint32, CHANNELS + 1> DEPENDENT_START{{0, 1, 2, 4, 5, 5, 5}};
constexpr StaticArray<uint32, 5> DEPENDENTS{{0, 0, 1, 3, 2}};
constexpr Kind OUTPUT[] = {Kind::Float32};

Status Integral(const Event& event, Commands& inoutCommands) noexcept
{
    return inoutCommands.Write(1, Kind::Float32, event.Inputs[1] * (1 + event.Inputs[0]));
}

Status Normalize(const Event& event, Commands& inoutCommands) noexcept
{
    return inoutCommands.Write(1, Kind::Float32, event.Inputs[0] >= 10 ? 1 : 0);
}

Status Describe(const Event& event, Commands& inoutCommands) noexcept
{
    return inoutCommands.Write(1, Kind::Float32, event.Inputs[0] + 100);
}

Status Verify(const Event& event, Commands& inoutCommands) noexcept
{
    return inoutCommands.Write(1, Kind::Float32, event.Inputs[0] * 2);
}

struct Record
{
    uint32 Operation = 0;
    variables::Reason Why = variables::Reason::FirstUse;
    float64 Value = 0;
    bool operator==(const Record&) const noexcept = default;
};

/// Adapts one isolated RS2 generation per operation to the RV2 evaluator contract.
class Provider final : public variables::Evaluator
{
public:
    StaticArray<Host, STEPS> Hosts;
    StaticArray<float64, CHANNELS> Values{};
    StaticArray<Record, MAX_RECORDS> Trace{};
    usize TraceCount = 0;
    float64 Staged = 0;
    uint64 StagedRun = 0;

    void Load(usize operation, const Program& program) noexcept
    {
        Batch batch;
        LUDUS_REQUIRE(Hosts[operation].Apply(LIVE, {&program, 1}, {}, batch) == Status::Committed);
    }

    variables::Outcome Evaluate(const variables::Invocation& invocation) noexcept override
    {
        const variables::Operation& plan = SCHEDULE[invocation.Operation];
        Event event{ .Owner = LIVE, .Trigger = Phase::InputsChanged, .Revision = static_cast<uint32>(invocation.Run) };
        for (uint32 i = 0; i < plan.InputCount; ++i)
        {
            event.Inputs[i] = Values[REFERENCES[plan.FirstInput + i]];
        }
        event.InputCount = plan.InputCount;
        Batch batch;
        if (Hosts[invocation.Operation].Dispatch(event, batch) != Status::Committed || batch.GetSize() != 1)
        {
            return variables::Outcome::Failed;
        }
        Staged = batch[0].Value;
        StagedRun = invocation.Run;
        LUDUS_REQUIRE(TraceCount < MAX_RECORDS);
        Trace[TraceCount++] = {invocation.Operation, invocation.Why, Staged};
        return variables::Outcome::Staged;
    }

    bool Publish(variables::Ticket ticket, uint64& outChanged) noexcept override
    {
        float64& value = Values[REFERENCES[SCHEDULE[ticket.Operation].FirstOutput]];
        outChanged = value != Staged ? 1 : 0;
        value = Staged;
        return ticket.Run == StagedRun;
    }

    void Discard(variables::Ticket) noexcept override {}
};

void Replay(Provider& inoutProvider) noexcept
{
    variables::Schedule schedule;
    const variables::Plan plan
    {
        .Operations = {SCHEDULE.GetData(), SCHEDULE.GetSize()},
        .References = {REFERENCES.GetData(), REFERENCES.GetSize()},
        .DependentStart = {DEPENDENT_START.GetData(), DEPENDENT_START.GetSize()},
        .Dependents = {DEPENDENTS.GetData(), DEPENDENTS.GetSize()},
        .ChannelCount = CHANNELS,
    };
    inoutProvider.Values[SLIT] = 1;
    inoutProvider.Values[LAMP] = 6;
    const StaticArray<uint32, 1> lamp{{LAMP}};
    const BorrowedView<const uint32> changed{lamp.GetData(), lamp.GetSize()};
    LUDUS_REQUIRE(schedule.Activate(plan, inoutProvider) == variables::Progress::Ready);
    LUDUS_REQUIRE(schedule.Present(1) == variables::Progress::Ready);
    // Two edits before one presentation coalesce into one evaluation.
    for (uint32 lampValue = 7; lampValue <= 8; ++lampValue)
    {
        inoutProvider.Values[LAMP] = lampValue;
        LUDUS_REQUIRE(schedule.Change(changed) == variables::Progress::Ready);
    }
    LUDUS_REQUIRE(schedule.Present(2) == variables::Progress::Ready);
    inoutProvider.Values[LAMP] = 6;
    LUDUS_REQUIRE(schedule.Change(changed) == variables::Progress::Ready);
    LUDUS_REQUIRE(schedule.Present(3) == variables::Progress::Ready);
    LUDUS_REQUIRE(schedule.Remove(LAMP) == variables::Progress::Ready);
    LUDUS_REQUIRE(schedule.Present(4) == variables::Progress::Ready);
    LUDUS_REQUIRE(schedule.Run(3) == variables::Progress::Blocked);
    LUDUS_REQUIRE(schedule.Restore(LAMP) == variables::Progress::Ready);
    LUDUS_REQUIRE(schedule.Present(5) == variables::Progress::Ready);
    LUDUS_REQUIRE(schedule.Refresh(0) == variables::Progress::Ready);
    LUDUS_REQUIRE(schedule.Present(6) == variables::Progress::Ready);
    LUDUS_REQUIRE(schedule.Run(3) == variables::Progress::Ready);
    LUDUS_REQUIRE(schedule.Run(3) == variables::Progress::Ready);
    const variables::Counters& counters = schedule.GetCounters();
    LUDUS_REQUIRE(counters.Unchanged == 5 && counters.Skipped == 2 && counters.Blocked == 4);
    Batch retired;
    for (Host& host : inoutProvider.Hosts)
    {
        LUDUS_REQUIRE(host.Retire(LIVE, retired) == Status::Committed);
    }
}

void CheckSchedule() noexcept
{
    Provider native;
    native.Load(0, {Phase::InputsChanged, OUTPUT, Integral, {}});
    native.Load(1, {Phase::InputsChanged, OUTPUT, Normalize, {}});
    native.Load(2, {Phase::InputsChanged, OUTPUT, Describe, {}});
    native.Load(3, {Phase::InputsChanged, OUTPUT, Verify, {}});
    Provider luau;
    constexpr StaticArray<const char*, STEPS> NAMES{{"integral", "normalize", "describe", "verify"}};
    for (usize i = 0; i < STEPS; ++i)
    {
        Fixture fixture;
        luau.Load(i, {Phase::InputsChanged, OUTPUT, nullptr, fixture.Read(NAMES[i])});
    }
    Replay(native);
    Replay(luau);
    // FirstUse x3, Changed x2 (the ratio stays 1), undo x2, rebind x1, refresh x1, run x2.
    constexpr usize EXPECTED = 11;
    LUDUS_REQUIRE(native.TraceCount == EXPECTED && luau.TraceCount == EXPECTED);
    for (usize i = 0; i < EXPECTED; ++i)
    {
        LUDUS_REQUIRE(native.Trace[i] == luau.Trace[i]);
    }
    LUDUS_REQUIRE(native.Values == luau.Values && luau.Values[2] == 12 && luau.Values[5] == 24);
    LUDUS_LOG_INFO(CATEGORY, "RV2 replay matched {} native and Luau evaluations", EXPECTED);
}

/// Every value phase receives its own inputs, and only those phases can write.
void CheckPhaseInputs() noexcept
{
    Fixture fixture;
    const BorrowedView<const uint8> code = fixture.Read("verify");
    constexpr float64 VALUE = 21;
    constexpr float64 INVALID = std::numeric_limits<float64>::infinity();
    const StaticArray<Phase, 5> phases{
        {Phase::Activated, Phase::InputsChanged, Phase::HostFrame, Phase::BeforeRender, Phase::ResultsReady}};
    for (const Phase phase : phases)
    {
        for (const Program& program : {Program{phase, OUTPUT, Verify, {}}, Program{phase, OUTPUT, nullptr, code}})
        {
            Host host;
            Batch batch;
            LUDUS_REQUIRE(host.Apply(LIVE, {&program, 1}, {}, batch, {&INVALID, 1}) == Status::InvalidValue);
            LUDUS_REQUIRE(host.Apply(LIVE, {&program, 1}, {}, batch, {&VALUE, 1}) == Status::Committed);
            Event event{ .Owner = LIVE, .Trigger = phase, .Revision = 1, .Frame = 1, .View = 1, .Render = 1 };
            for (const Phase next : {Phase::HostFrame, Phase::BeforeRender, Phase::Submitted, phase})
            {
                if (phase == Phase::Activated || phase == Phase::InputsChanged)
                {
                    break;
                }
                event.Trigger = next;
                event.Request = 1;
                event.Inputs[0] = next == phase ? VALUE : 0;
                event.InputCount = next == phase ? 1 : 0;
                LUDUS_REQUIRE(host.Dispatch(event, batch) == Status::Committed);
                if (next == phase)
                {
                    break;
                }
                LUDUS_REQUIRE(batch.IsEmpty() == true);
            }
            if (phase == Phase::InputsChanged)
            {
                event.Inputs[0] = VALUE;
                event.InputCount = 1;
                LUDUS_REQUIRE(host.Dispatch(event, batch) == Status::Committed);
            }
            LUDUS_REQUIRE(batch.GetSize() == 1 && batch[0].Value == VALUE * 2);
        }
    }
    for (const Phase phase : {Phase::Submitted, Phase::AccumulationComplete, Phase::Retired, Phase::Observe})
    {
        Host host;
        Batch batch;
        const Program program{phase, OUTPUT, Verify, {}};
        LUDUS_REQUIRE(host.Apply(LIVE, {&program, 1}, {}, batch) == Status::InvalidPlan);
    }
}

void Measure(bool isEnabled) noexcept
{
    constexpr usize COUNT = 1000;
    constexpr usize P95 = 949;
    StaticArray<uint64, COUNT> durations{};
    Host host;
    Batch batch;
    if (isEnabled == true)
    {
        Fixture fixture;
        const Program program[] = {{Phase::BeforeRender, GAIN, nullptr, fixture.Read("meter1")}};
        LUDUS_REQUIRE(host.Apply(LIVE, program, {}, batch) == Status::Committed);
    }
    const Status expected = isEnabled == true ? Status::Committed : Status::Ignored;
    for (uint32 i = 1; i <= COUNT; ++i)
    {
        const uint64 start = time::NowTicks();
        LUDUS_REQUIRE(host.Dispatch({ .Owner = LIVE, .Trigger = Phase::HostFrame, .Frame = i }, batch) == expected);
        LUDUS_REQUIRE(host.Dispatch(
                          {
                              .Owner = LIVE,
                              .Trigger = Phase::BeforeRender,
                              .Frame = i,
                              .View = 1,
                              .Render = i,
                          },
                          batch) == expected);
        LUDUS_REQUIRE(host.Dispatch({ .Owner = LIVE, .Trigger = Phase::Submitted, .Frame = i, .View = 1, .Render = i },
                                    batch) == expected);
        durations[i - 1] = time::NowTicks() - start;
    }
    Sort(durations.GetData(), durations.GetSize(), [](uint64 left, uint64 right) noexcept { return left < right; });
    LUDUS_LOG_INFO(CATEGORY,
                   "Enabled {} p50 {} ns p95 {} ns VM {} bytes",
                   isEnabled,
                   durations[COUNT / 2],
                   durations[P95],
                   host.GetLiveBytes());
}
} // namespace

int main()
{
    logging::LogConfig config;
    config.EnableFile = false;
    config.EnableDebugger = false;
    LUDUS_REQUIRE(logging::LogSystem::Initialize(config).Status == logging::LogStatus::Ok);
    CheckReplacement();
    CheckSchedule();
    CheckPhaseInputs();
    ExerciseLoop();
    CheckResults();
    CheckOrder();
    CheckRollback();
    CheckFailure("duplicate", Status::Denied);
    CheckFailure("denied", Status::Denied, RejectWrite);
    CheckFailure("wrong", Status::Denied, RejectLayout);
    CheckFailure("invalid", Status::InvalidValue, RejectValue);
    CheckFailure("loop", Status::Instructions);
    CheckFailure("steps", Status::Instructions, nullptr, { .Instructions = 300 });
    CheckFailure("heap", Status::Memory);
    CheckFailure("flood", Status::Capacity, nullptr, { .Messages = TRACE_FIELDS + 1 });
    Measure(false);
    Measure(true);
    logging::LogSystem::Shutdown();
    return 0;
}
