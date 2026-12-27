#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/worker_queue.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/runtime/render_variables/schedule.hpp>

#include "variables.hpp"

#include <catch2/catch_test_macros.hpp>

#include <initializer_list>

namespace
{
using namespace ludus::runtime::variables;
using ludus::foundation::float64;
using ludus::foundation::StaticArray;

// Channels of the aperture example: sources first, then one variable per operation output.
constexpr uint32 SLIT = 0;
constexpr uint32 LAMP = 1;
constexpr uint32 CAMERA = 2;
constexpr uint32 TIME = 3;
constexpr uint32 CURVE = 4;
constexpr uint32 POWER = 5;
constexpr uint32 RATIO = 6;
constexpr uint32 LABEL = 7;
constexpr uint32 PHASE = 8;
constexpr uint32 FRAMES = 9;
constexpr uint32 EXPOSURE = 10;
constexpr uint32 HISTORY = 11;
constexpr uint32 CHECK = 12;
constexpr uint32 CHANNELS = 13;

// Operations in stable topological order.
constexpr uint32 START = 0;
constexpr uint32 INTEGRAL = 1;
constexpr uint32 NORMALIZE = 2;
constexpr uint32 DESCRIBE = 3;
constexpr uint32 ANIMATE = 4;
constexpr uint32 TICK = 5;
constexpr uint32 EXPOSE = 6;
constexpr uint32 ACCUMULATE = 7;
constexpr uint32 VERIFY = 8;
constexpr usize OPERATION_COUNT = 9;

constexpr float64 BRIGHT = 10;

/// Owns plan tables built the way the tool builds them, including the reverse edges.
struct Tables
{
    StaticArray<Operation, MAX_OPERATIONS> Operations{};
    StaticArray<uint32, MAX_REFERENCES> References{};
    StaticArray<uint32, MAX_CHANNELS + 1> DependentStart{};
    StaticArray<uint32, MAX_REFERENCES> Dependents{};
    usize OperationCount = 0;
    usize ReferenceCount = 0;
    usize DependentCount = 0;

    uint32 Append(std::initializer_list<uint32> channels) noexcept
    {
        const uint32 first = static_cast<uint32>(ReferenceCount);
        for (const uint32 channel : channels)
        {
            References[ReferenceCount++] = channel;
        }
        return first;
    }

    void Add(Trigger when,
             std::initializer_list<uint32> inputs,
             std::initializer_list<uint32> previous,
             std::initializer_list<uint32> outputs) noexcept
    {
        Operation& operation = Operations[OperationCount++];
        operation.When = when;
        operation.FirstInput = Append(inputs);
        operation.InputCount = static_cast<uint32>(inputs.size());
        operation.FirstPrevious = Append(previous);
        operation.PreviousCount = static_cast<uint32>(previous.size());
        operation.FirstOutput = Append(outputs);
        operation.OutputCount = static_cast<uint32>(outputs.size());
    }

    Plan Finish(uint32 channelCount) noexcept
    {
        DependentCount = 0;
        for (uint32 channel = 0; channel < channelCount; ++channel)
        {
            DependentStart[channel] = static_cast<uint32>(DependentCount);
            for (uint32 position = 0; position < OperationCount; ++position)
            {
                const Operation& operation = Operations[position];
                for (uint32 i = operation.FirstInput; i < operation.FirstInput + operation.InputCount; ++i)
                {
                    if (References[i] == channel)
                    {
                        Dependents[DependentCount++] = position;
                    }
                }
            }
        }
        DependentStart[channelCount] = static_cast<uint32>(DependentCount);
        return
        {
            .Operations = {Operations.GetData(), OperationCount},
            .References = {References.GetData(), ReferenceCount},
            .DependentStart = {DependentStart.GetData(), channelCount + usize{1}},
            .Dependents = {Dependents.GetData(), DependentCount},
            .ChannelCount = channelCount,
        };
    }
};

Tables MakeAperture() noexcept
{
    Tables tables;
    tables.Add(Trigger::Activated, {}, {}, {CURVE});
    tables.Add(Trigger::InputsChanged, {SLIT, LAMP}, {}, {POWER});
    tables.Add(Trigger::InputsChanged, {POWER}, {}, {RATIO});
    tables.Add(Trigger::InputsChanged, {RATIO}, {}, {LABEL});
    tables.Add(Trigger::InputsChanged, {TIME}, {}, {PHASE});
    tables.Add(Trigger::HostFrame, {}, {FRAMES}, {FRAMES});
    tables.Add(Trigger::BeforeRender, {CURVE, RATIO, PHASE, CAMERA}, {}, {EXPOSURE});
    tables.Add(Trigger::Completion, {EXPOSURE}, {HISTORY}, {HISTORY});
    tables.Add(Trigger::RunOnce, {POWER}, {}, {CHECK});
    return tables;
}

/// One recorded evaluation. Native and provider traces must agree field by field.
struct Record
{
    uint32 Operation = 0;
    Reason Why = Reason::FirstUse;
    uint64 View = 0;
    uint64 Render = 0;
    float64 Value = 0;
    bool operator==(const Record&) const noexcept = default;
};

constexpr usize MAX_RECORDS = 4096;

/// Host-side values and the example's C++ operations. Values are scalar per channel;
/// two views write the same channel in turn, which the trace distinguishes by view.
class Aperture final : public Evaluator
{
public:
    StaticArray<float64, CHANNELS> Values{};
    StaticArray<uint64, OPERATION_COUNT> Calls{};
    StaticArray<Record, MAX_RECORDS> Trace{};
    usize TraceCount = 0;
    usize Discarded = 0;
    uint32 SlowOperation = OPERATION_COUNT;
    uint32 FailingOperation = OPERATION_COUNT;
    uint64 JobRun = 0;
    float64 JobValue = 0;
    float64 Staged = 0;
    uint64 StagedRun = 0;

    Aperture() noexcept
    {
        Values[SLIT] = 1;
        Values[LAMP] = 6;
        Values[TIME] = 0.25;
    }

    [[nodiscard]] float64 Compute(const Invocation& invocation) const noexcept
    {
        switch (invocation.Operation)
        {
            case START:
                return 2;
            case INTEGRAL:
                return Values[LAMP] * (1 + Values[SLIT]);
            case NORMALIZE:
                return Values[POWER] >= BRIGHT ? 1 : 0;
            case DESCRIBE:
                return Values[RATIO] + 100;
            case ANIMATE:
                return Values[TIME] * 2;
            case TICK:
                return Values[FRAMES] + 1;
            case EXPOSE:
                return Values[CURVE] * Values[RATIO] + Values[PHASE] + Values[CAMERA] +
                       static_cast<float64>(invocation.View);
            case ACCUMULATE:
                return Values[HISTORY] + Values[EXPOSURE];
            default:
                return Values[POWER];
        }
    }

    Outcome Evaluate(const Invocation& invocation) noexcept override
    {
        ++Calls[invocation.Operation];
        const float64 value = Compute(invocation);
        if (TraceCount < MAX_RECORDS)
        {
            Trace[TraceCount++] = {invocation.Operation, invocation.Why, invocation.View, invocation.Render, value};
        }
        if (invocation.Operation == FailingOperation)
        {
            return Outcome::Failed;
        }
        if (invocation.Operation == SlowOperation)
        {
            if (invocation.CanDefer == false)
            {
                return Outcome::Busy;
            }
            // A worker computes from the frozen inputs; the value is fixed now.
            JobRun = invocation.Run;
            JobValue = value;
            return Outcome::Deferred;
        }
        StagedRun = invocation.Run;
        Staged = value;
        return Outcome::Staged;
    }

    bool Publish(Ticket ticket, uint64& outChanged) noexcept override
    {
        const float64 value = ticket.Run == JobRun ? JobValue : Staged;
        if (ticket.Run != JobRun && ticket.Run != StagedRun)
        {
            return false;
        }
        const uint32 output = GetOutput(ticket.Operation);
        outChanged = Values[output] != value ? 1 : 0;
        Values[output] = value;
        return true;
    }

    void Discard(Ticket ticket) noexcept override
    {
        ++Discarded;
        if (ticket.Run == JobRun)
        {
            JobRun = 0;
        }
    }

    static uint32 GetOutput(uint32 operation) noexcept
    {
        constexpr StaticArray<uint32, OPERATION_COUNT> OUTPUTS{
            {CURVE, POWER, RATIO, LABEL, PHASE, FRAMES, EXPOSURE, HISTORY, CHECK}};
        return OUTPUTS[operation];
    }
};

uint64 GetVersion(const Schedule& schedule, uint32 channel, State expected = State::Ready)
{
    uint64 version = 0;
    REQUIRE(schedule.GetState(channel, version) == expected);
    return version;
}

void Edit(Schedule& inoutSchedule, Aperture& inoutAperture, uint32 channel, float64 value)
{
    inoutAperture.Values[channel] = value;
    const StaticArray<uint32, 1> changed{{channel}};
    REQUIRE(inoutSchedule.Change({changed.GetData(), changed.GetSize()}) == Progress::Ready);
}

TEST_CASE("RV2 evaluates derived values once on first use and skips clean presentations")
{
    Tables tables = MakeAperture();
    Aperture aperture;
    Schedule schedule;
    REQUIRE(schedule.Activate(tables.Finish(CHANNELS), aperture) == Progress::Ready);
    CHECK(GetVersion(schedule, POWER, State::Unset) == 0);
    REQUIRE(schedule.Present(1) == Progress::Ready);
    CHECK(aperture.Values[POWER] == 12);
    CHECK(aperture.Values[LABEL] == 101);
    const Counters& counters = schedule.GetCounters();
    CHECK(counters.Evaluations[static_cast<usize>(Reason::FirstUse)] == 5);
    CHECK(counters.Evaluations[static_cast<usize>(Reason::Presentation)] == 1);
    const uint64 visited = counters.Visited;
    for (uint64 frame = 2; frame <= 1001; ++frame)
    {
        REQUIRE(schedule.Present(frame) == Progress::Ready);
    }
    CHECK(counters.Visited == visited);
    CHECK(aperture.Calls[INTEGRAL] == 1);
    CHECK(aperture.Calls[START] == 1);
    CHECK(aperture.Calls[TICK] == 1001);
    CHECK(aperture.Values[FRAMES] == 1001);
    CHECK(schedule.Present(1001) == Progress::Stale);
}

TEST_CASE("RV2 coalesces a burst, follows undo and stops at unchanged outputs")
{
    Tables tables = MakeAperture();
    Aperture aperture;
    Schedule schedule;
    REQUIRE(schedule.Activate(tables.Finish(CHANNELS), aperture) == Progress::Ready);
    REQUIRE(schedule.Present(1) == Progress::Ready);
    const uint64 power = GetVersion(schedule, POWER);
    const uint64 ratio = GetVersion(schedule, RATIO);
    for (uint32 step = 0; step < 5; ++step)
    {
        Edit(schedule, aperture, LAMP, 7 + step);
    }
    REQUIRE(schedule.Present(2) == Progress::Ready);
    CHECK(aperture.Calls[INTEGRAL] == 2);
    CHECK(aperture.Values[POWER] == 22);
    CHECK(GetVersion(schedule, POWER) == power + 1);
    // The ratio stays 1, so the description never runs again.
    CHECK(aperture.Calls[NORMALIZE] == 2);
    CHECK(GetVersion(schedule, RATIO) == ratio);
    CHECK(aperture.Calls[DESCRIBE] == 1);
    CHECK(schedule.GetCounters().Unchanged == 1);

    // Undo restores the value with a new version, through the same path.
    Edit(schedule, aperture, LAMP, 6);
    REQUIRE(schedule.Present(3) == Progress::Ready);
    CHECK(aperture.Values[POWER] == 12);
    CHECK(GetVersion(schedule, POWER) == power + 2);
    CHECK(schedule.GetCounters().Evaluations[static_cast<usize>(Reason::Changed)] == 4);

    // Camera motion reaches only the render operation; a source cannot be written twice.
    Edit(schedule, aperture, CAMERA, 3);
    REQUIRE(schedule.Present(4) == Progress::Ready);
    CHECK(aperture.Calls[INTEGRAL] == 3);
    const StaticArray<uint32, 2> produced{{LAMP, POWER}};
    CHECK(schedule.Change({produced.GetData(), produced.GetSize()}) == Progress::Denied);
    CHECK(aperture.Values[LAMP] == 6);
}

TEST_CASE("RV2 finishes only the completion operations a host selects")
{
    Tables tables = MakeAperture();
    Aperture aperture;
    Schedule schedule;
    REQUIRE(schedule.Activate(tables.Finish(CHANNELS), aperture) == Progress::Ready);
    REQUIRE(schedule.Present(1) == Progress::Ready);
    REQUIRE(schedule.Prepare(1, 1) == Progress::Ready);
    const float64 before = aperture.Values[HISTORY];
    uint64 version = 0;
    const State state = schedule.GetState(HISTORY, version);
    REQUIRE(schedule.Finish(1, 1, 0) == Progress::Ready);
    CHECK(aperture.Values[HISTORY] == before);
    uint64 unchanged = 0;
    CHECK(schedule.GetState(HISTORY, unchanged) == state);
    CHECK(unchanged == version);
    // The render is finished, so its results cannot arrive twice.
    CHECK(schedule.Finish(1, 1) == Progress::Stale);
    REQUIRE(schedule.Prepare(1, 2) == Progress::Ready);
    REQUIRE(schedule.Finish(1, 2) == Progress::Ready);
    CHECK(aperture.Values[HISTORY] != before);
}

TEST_CASE("RV3 finishes one accumulating render again only after it is reopened")
{
    Tables tables = MakeAperture();
    Aperture aperture;
    Schedule schedule;
    CHECK(schedule.Reopen(1, 1) == Progress::Inactive);
    REQUIRE(schedule.Activate(tables.Finish(CHANNELS), aperture) == Progress::Ready);
    REQUIRE(schedule.Present(1) == Progress::Ready);
    REQUIRE(schedule.Prepare(1, 1) == Progress::Ready);
    REQUIRE(schedule.Finish(1, 1) == Progress::Ready);
    const float64 first = aperture.Values[HISTORY];
    CHECK(schedule.Finish(1, 1) == Progress::Stale);
    REQUIRE(schedule.Reopen(1, 1) == Progress::Ready);
    // Reopening runs nothing by itself.
    CHECK(aperture.Values[HISTORY] == first);
    REQUIRE(schedule.Finish(1, 1) == Progress::Ready);
    CHECK(aperture.Values[HISTORY] != first);
    CHECK(schedule.Reopen(1, 2) == Progress::Stale);
    CHECK(schedule.Reopen(2, 1) == Progress::Stale);
    CHECK(schedule.Reopen(0, 0) == Progress::Stale);
}

TEST_CASE("RV2 serves two views, reuses retried renders and pauses with time")
{
    Tables tables = MakeAperture();
    Aperture aperture;
    Schedule schedule;
    REQUIRE(schedule.Activate(tables.Finish(CHANNELS), aperture) == Progress::Ready);
    REQUIRE(schedule.Present(1) == Progress::Ready);
    REQUIRE(schedule.Prepare(1, 1) == Progress::Ready);
    CHECK(aperture.Values[EXPOSURE] == 3.5);
    REQUIRE(schedule.Prepare(2, 1) == Progress::Ready);
    CHECK(aperture.Values[EXPOSURE] == 4.5);
    CHECK(schedule.Prepare(1, 1) == Progress::Reused);
    CHECK(schedule.Prepare(1, 0) == Progress::Denied);
    CHECK(aperture.Calls[EXPOSE] == 2);
    CHECK(aperture.Calls[INTEGRAL] == 1);
    REQUIRE(schedule.Finish(2, 1) == Progress::Ready);
    CHECK(aperture.Values[HISTORY] == 4.5);
    CHECK(schedule.Finish(2, 1) == Progress::Stale);
    CHECK(schedule.Finish(1, 7) == Progress::Stale);

    // Paused presentations leave time and its consumers alone.
    for (uint64 frame = 2; frame < 10; ++frame)
    {
        REQUIRE(schedule.Present(frame) == Progress::Ready);
    }
    CHECK(aperture.Calls[ANIMATE] == 1);
    Edit(schedule, aperture, TIME, 0.5);
    REQUIRE(schedule.Present(10) == Progress::Ready);
    REQUIRE(schedule.Prepare(1, 2) == Progress::Ready);
    CHECK(aperture.Values[PHASE] == 1);
    CHECK(aperture.Values[EXPOSURE] == 4);
    CHECK(schedule.Prepare(1, 1) == Progress::Stale);
    REQUIRE(schedule.Finish(1, 2) == Progress::Ready);
    CHECK(aperture.Values[HISTORY] == 8.5);

    for (uint64 view = 3; view <= MAX_VIEWS; ++view)
    {
        REQUIRE(schedule.Prepare(view, 1) == Progress::Ready);
    }
    CHECK(schedule.Prepare(MAX_VIEWS + 1, 1) == Progress::Capacity);
    REQUIRE(schedule.CloseView(2) == Progress::Ready);
    CHECK(schedule.Prepare(MAX_VIEWS + 1, 1) == Progress::Ready);
    CHECK(schedule.CloseView(2) == Progress::Stale);
}

TEST_CASE("RV2 blocks consumers of a removed source until it is rebound")
{
    Tables tables = MakeAperture();
    Aperture aperture;
    Schedule schedule;
    REQUIRE(schedule.Activate(tables.Finish(CHANNELS), aperture) == Progress::Ready);
    REQUIRE(schedule.Present(1) == Progress::Ready);
    REQUIRE(schedule.Remove(LAMP) == Progress::Ready);
    CHECK(schedule.Remove(LAMP) == Progress::Denied);
    REQUIRE(schedule.Present(2) == Progress::Ready);
    (void)GetVersion(schedule, POWER, State::Failed);
    (void)GetVersion(schedule, LABEL, State::Failed);
    CHECK(schedule.Prepare(1, 1) == Progress::Blocked);
    CHECK(schedule.Run(VERIFY) == Progress::Blocked);
    CHECK(aperture.Calls[INTEGRAL] == 1);
    CHECK(aperture.Calls[EXPOSE] == 0);
    Edit(schedule, aperture, SLIT, 1);
    const StaticArray<uint32, 1> removed{{LAMP}};
    CHECK(schedule.Change({removed.GetData(), removed.GetSize()}) == Progress::Denied);

    REQUIRE(schedule.Restore(LAMP) == Progress::Ready);
    REQUIRE(schedule.Present(3) == Progress::Ready);
    CHECK(aperture.Calls[INTEGRAL] == 2);
    CHECK(aperture.Calls[NORMALIZE] == 1);
    CHECK(schedule.GetCounters().Skipped == 2);
    (void)GetVersion(schedule, LABEL);
    CHECK(schedule.Prepare(1, 1) == Progress::Ready);
}

TEST_CASE("RV2 runs slow work as one job, keeps the newest revision and never waits")
{
    Tables tables = MakeAperture();
    Aperture aperture;
    aperture.SlowOperation = INTEGRAL;
    Schedule schedule;
    REQUIRE(schedule.Activate(tables.Finish(CHANNELS), aperture) == Progress::Ready);
    REQUIRE(schedule.Present(1) == Progress::Ready);
    const uint64 first = aperture.JobRun;
    REQUIRE(first != 0);
    (void)GetVersion(schedule, POWER, State::Pending);
    CHECK(schedule.Prepare(1, 1) == Progress::Pending);
    CHECK(schedule.Run(INTEGRAL) == Progress::Pending);
    Edit(schedule, aperture, LAMP, 8);
    Edit(schedule, aperture, LAMP, 9);
    REQUIRE(schedule.Present(2) == Progress::Ready);
    CHECK(aperture.Calls[INTEGRAL] == 1);
    CHECK(schedule.Complete({INTEGRAL, first + 1}, true) == Progress::Stale);
    CHECK(schedule.Complete({INTEGRAL, first}, true) == Progress::Stale);
    CHECK(aperture.Values[POWER] == 0);
    REQUIRE(schedule.Present(3) == Progress::Ready);
    CHECK(aperture.Calls[INTEGRAL] == 2);
    REQUIRE(schedule.Complete({INTEGRAL, aperture.JobRun}, true) == Progress::Ready);
    CHECK(aperture.Values[POWER] == 18);
    REQUIRE(schedule.Present(4) == Progress::Ready);
    CHECK(schedule.Prepare(1, 1) == Progress::Ready);
    CHECK(schedule.GetCounters().Stale == 1);
    CHECK(schedule.GetCounters().Evaluations[static_cast<usize>(Reason::FirstUse)] == 6);

    // Cancellation fails the outputs; a late result cannot publish, Retry evaluates again.
    REQUIRE(schedule.Run(INTEGRAL) == Progress::Pending);
    const uint64 cancelled = aperture.JobRun;
    REQUIRE(schedule.Cancel(INTEGRAL) == Progress::Ready);
    CHECK(schedule.Cancel(INTEGRAL) == Progress::Stale);
    CHECK(schedule.Complete({INTEGRAL, cancelled}, true) == Progress::Stale);
    (void)GetVersion(schedule, POWER, State::Failed);
    REQUIRE(schedule.Present(5) == Progress::Ready);
    CHECK(aperture.Calls[INTEGRAL] == 3);
    REQUIRE(schedule.Retry(INTEGRAL) == Progress::Ready);
    REQUIRE(schedule.Present(6) == Progress::Ready);
    const uint64 unchanged = schedule.GetCounters().Unchanged;
    REQUIRE(schedule.Complete({INTEGRAL, aperture.JobRun}, true) == Progress::Ready);
    CHECK(schedule.GetCounters().Unchanged == unchanged + 1);
    CHECK(schedule.Prepare(1, 2) == Progress::Ready);

    // Retirement discards a running job; its completion is stale.
    Edit(schedule, aperture, LAMP, 1);
    REQUIRE(schedule.Present(7) == Progress::Ready);
    const uint64 retired = aperture.JobRun;
    schedule.Retire();
    CHECK(aperture.JobRun == 0);
    CHECK(schedule.Complete({INTEGRAL, retired}, true) == Progress::Stale);
    CHECK(schedule.Present(8) == Progress::Inactive);
}

TEST_CASE("RV2 recovers from failure and separates explicit runs from changes")
{
    Tables tables = MakeAperture();
    Aperture aperture;
    aperture.FailingOperation = INTEGRAL;
    Schedule schedule;
    REQUIRE(schedule.Activate(tables.Finish(CHANNELS), aperture) == Progress::Ready);
    REQUIRE(schedule.Present(1) == Progress::Ready);
    (void)GetVersion(schedule, POWER, State::Failed);
    CHECK(schedule.Prepare(1, 1) == Progress::Blocked);
    REQUIRE(schedule.Present(2) == Progress::Ready);
    CHECK(aperture.Calls[INTEGRAL] == 1);
    aperture.FailingOperation = OPERATION_COUNT;
    REQUIRE(schedule.Retry(INTEGRAL) == Progress::Ready);
    REQUIRE(schedule.Present(3) == Progress::Ready);
    CHECK(schedule.GetCounters().Evaluations[static_cast<usize>(Reason::ExplicitRun)] == 1);
    CHECK(schedule.Prepare(1, 1) == Progress::Ready);
    CHECK(schedule.Retry(INTEGRAL) == Progress::Ready);

    // A failed edit keeps the last value unavailable rather than mixing old and new inputs.
    aperture.FailingOperation = INTEGRAL;
    Edit(schedule, aperture, SLIT, 2);
    REQUIRE(schedule.Present(4) == Progress::Ready);
    CHECK(aperture.Values[POWER] == 12);
    CHECK(schedule.Prepare(1, 2) == Progress::Blocked);
    aperture.FailingOperation = OPERATION_COUNT;
    Edit(schedule, aperture, SLIT, 1);
    REQUIRE(schedule.Present(5) == Progress::Ready);
    CHECK(schedule.Prepare(1, 2) == Progress::Ready);

    const uint64 check = GetVersion(schedule, CHECK, State::Unset);
    REQUIRE(schedule.Run(VERIFY) == Progress::Ready);
    REQUIRE(schedule.Run(VERIFY) == Progress::Ready);
    CHECK(GetVersion(schedule, CHECK) == check + 1);
    CHECK(schedule.Run(EXPOSE) == Progress::Denied);
    CHECK(schedule.Refresh(TICK) == Progress::Denied);
    const uint64 unchanged = schedule.GetCounters().Unchanged;
    REQUIRE(schedule.Refresh(INTEGRAL) == Progress::Ready);
    REQUIRE(schedule.Present(6) == Progress::Ready);
    CHECK(schedule.GetCounters().Unchanged == unchanged + 1);
    CHECK(aperture.Calls[NORMALIZE] == 1);
}

TEST_CASE("RV2 rejects inconsistent plans and accepts the compiled fixture")
{
    Aperture aperture;
    Schedule schedule;
    Tables tables = MakeAperture();
    Plan plan = tables.Finish(CHANNELS);
    tables.Dependents[0] = 0;
    CHECK(schedule.Activate(plan, aperture) == Progress::InvalidPlan);
    CHECK(schedule.Present(1) == Progress::Inactive);

    Tables backward;
    backward.Add(Trigger::InputsChanged, {1}, {}, {0});
    backward.Add(Trigger::InputsChanged, {SLIT}, {}, {1});
    CHECK(schedule.Activate(backward.Finish(2), aperture) == Progress::InvalidPlan);
    Tables writers;
    writers.Add(Trigger::InputsChanged, {SLIT}, {}, {1});
    writers.Add(Trigger::InputsChanged, {SLIT}, {}, {1});
    CHECK(schedule.Activate(writers.Finish(2), aperture) == Progress::InvalidPlan);
    Tables range;
    range.Add(Trigger::InputsChanged, {SLIT}, {}, {2});
    CHECK(schedule.Activate(range.Finish(2), aperture) == Progress::InvalidPlan);
    Tables feedback;
    feedback.Add(Trigger::InputsChanged, {SLIT}, {1}, {1});
    CHECK(schedule.Activate(feedback.Finish(2), aperture) == Progress::Ready);

    using namespace ludus::runtime::variables::generated;
    REQUIRE(schedule.Activate(MakePlan(), aperture) == Progress::Ready);
    CHECK(OPERATIONS_COUNT == ATTACHMENTS_COUNT);
    CHECK(GetVersion(schedule, 0) == 1);
    StaticArray<uint32, CHANNEL_COUNT> sources{};
    usize count = 0;
    for (uint32 channel = 0; channel < CHANNEL_COUNT; ++channel)
    {
        uint64 version = 0;
        if (schedule.GetState(channel, version) == State::Ready)
        {
            sources[count++] = channel;
        }
    }
    REQUIRE(schedule.Change({sources.GetData(), count}) == Progress::Ready);
}

TEST_CASE("RV2 publishes a worker result between frames without waiting")
{
    using namespace ludus::foundation::threading;
    Tables tables = MakeAperture();
    Aperture aperture;
    aperture.SlowOperation = INTEGRAL;
    Schedule schedule;
    WorkerQueue queue;
    if (queue.Initialize() != WorkerQueueStatus::Ready)
    {
        SKIP("No native worker thread on this platform.");
    }
    REQUIRE(schedule.Activate(tables.Finish(CHANNELS), aperture) == Progress::Ready);
    REQUIRE(schedule.Present(1) == Progress::Ready);

    struct Job
    {
        Schedule& Owner;
        uint64 Run;
        float64 Input;
        float64 Output = 0;
        Progress Result = Progress::Inactive;
    };
    Job job{schedule, aperture.JobRun, aperture.JobValue};
    const WorkerQueueStatus submitted = queue.Submit(
        [](void* contextOrNull) noexcept {
            Job& work = *static_cast<Job*>(contextOrNull);
            float64 total = 0;
            for (uint32 i = 0; i < 100000; ++i)
            {
                total += work.Input * 1e-5;
            }
            work.Output = total;
        },
        [](void* contextOrNull) noexcept {
            Job& work = *static_cast<Job*>(contextOrNull);
            work.Result = work.Owner.Complete({INTEGRAL, work.Run}, true);
        },
        &job);
    REQUIRE(submitted == WorkerQueueStatus::Ready);
    uint64 frame = 2;
    uint64 longest = 0;
    while (job.Result == Progress::Inactive)
    {
        const uint64 start = ludus::foundation::time::NowTicks();
        REQUIRE(schedule.Present(frame) == Progress::Ready);
        const Progress prepared = schedule.Prepare(1, frame);
        const uint64 elapsed = ludus::foundation::time::NowTicks() - start;
        longest = elapsed > longest ? elapsed : longest;
        REQUIRE((prepared == Progress::Pending || prepared == Progress::Ready));
        (void)queue.Poll();
        ++frame;
    }
    CHECK(job.Result == Progress::Ready);
    CHECK(aperture.Values[POWER] == 12);
    REQUIRE(schedule.Present(frame) == Progress::Ready);
    CHECK(schedule.Prepare(1, frame) == Progress::Ready);
    REQUIRE(queue.Shutdown() == WorkerQueueStatus::Ready);
    WARN("RV2 worker job: " << frame << " presentations while pending, longest owner boundary " << longest << " ns");
}

TEST_CASE("RV2 measures cold activation, an edit burst and 1,000 unchanged presentations")
{
    constexpr usize COUNT = 1000;
    constexpr usize P95 = 949;
    StaticArray<uint64, COUNT> durations{};
    Tables tables = MakeAperture();
    Aperture aperture;
    Schedule schedule;
    const Plan plan = tables.Finish(CHANNELS);

    uint64 start = ludus::foundation::time::NowTicks();
    REQUIRE(schedule.Activate(plan, aperture) == Progress::Ready);
    REQUIRE(schedule.Present(1) == Progress::Ready);
    REQUIRE(schedule.Prepare(1, 1) == Progress::Ready);
    REQUIRE(schedule.Prepare(2, 1) == Progress::Ready);
    const uint64 cold = ludus::foundation::time::NowTicks() - start;

    // One hundred committed change sets of two sources, then one presentation.
    const StaticArray<uint32, 2> edited{{LAMP, SLIT}};
    bool isAccepted = true;
    start = ludus::foundation::time::NowTicks();
    for (uint32 edit = 0; edit < 100; ++edit)
    {
        aperture.Values[LAMP] = 6 + edit;
        isAccepted = schedule.Change({edited.GetData(), edited.GetSize()}) == Progress::Ready && isAccepted == true;
    }
    const Progress presented = schedule.Present(2);
    const uint64 burst = ludus::foundation::time::NowTicks() - start;
    REQUIRE(isAccepted == true);
    REQUIRE(presented == Progress::Ready);
    CHECK(aperture.Calls[INTEGRAL] == 2);

    const Counters before = schedule.GetCounters();
    const usize trace = aperture.TraceCount;
    for (uint64 i = 0; i < COUNT; ++i)
    {
        const uint64 frame = i + 3;
        start = ludus::foundation::time::NowTicks();
        REQUIRE(schedule.Present(frame) == Progress::Ready);
        REQUIRE(schedule.Prepare(1, frame) == Progress::Ready);
        REQUIRE(schedule.Prepare(2, frame) == Progress::Ready);
        REQUIRE(schedule.Prepare(1, frame) == Progress::Reused);
        durations[i] = ludus::foundation::time::NowTicks() - start;
    }
    const Counters& after = schedule.GetCounters();
    // Clean frames revisit no derived operation; only the phase operations run.
    CHECK(after.Visited == before.Visited);
    CHECK(after.Evaluations[static_cast<usize>(Reason::Changed)] ==
          before.Evaluations[static_cast<usize>(Reason::Changed)]);
    CHECK(aperture.TraceCount - trace == COUNT * 3);
    CHECK(after.Reused - before.Reused == COUNT);
    ludus::foundation::Sort(durations.GetData(), durations.GetSize(), [](uint64 left, uint64 right) noexcept {
        return left < right;
    });
    WARN("RV2 ns: cold " << cold << ", 100-commit burst " << burst << ", clean frame p50 " << durations[COUNT / 2]
                         << " p95 " << durations[P95] << "; skipped " << after.Skipped << ", visited " << after.Visited
                         << ", schedule storage " << sizeof(Schedule) << " bytes");
}
} // namespace
