#include <ludus/runtime/render_callbacks/session.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

namespace
{
using namespace ludus::runtime::render_callbacks;
using ludus::foundation::float32;
using ludus::foundation::StaticArray;
using ludus::runtime::variables::State;
using ludus::runtime::variables::Trigger;
namespace variables = ludus::runtime::variables;

// exposure --Double(on change)--> gain --Accumulate(each frame, reads its previous total)--> total
// total --Publish(before render)--> level --Halve(on change)--> half. Fit(on demand) --> fitted.
enum Slot : uint8
{
    EXPOSURE,
    GAIN,
    TOTAL,
    LEVEL,
    HALF,
    FITTED,
    SLOT_COUNT,
};

enum Position : uint8
{
    DOUBLE,
    ACCUMULATE,
    PUBLISH,
    HALVE,
    FIT,
    OPERATION_COUNT,
};

constexpr uint32 VALUE_BYTES = sizeof(float32);
constexpr LayoutNode NODES[] = {{LayoutKind::Float32, 0}};
constexpr uint32 REFERENCES[] = {EXPOSURE, GAIN, GAIN, TOTAL, TOTAL, TOTAL, LEVEL, LEVEL, HALF, FITTED};
constexpr variables::Operation OPERATIONS[] = {
    {Trigger::InputsChanged, 0, 1, 0, 0, 1, 1},
    {Trigger::HostFrame, 2, 1, 3, 1, 4, 1},
    {Trigger::BeforeRender, 5, 1, 0, 0, 6, 1},
    {Trigger::InputsChanged, 7, 1, 0, 0, 8, 1},
    {Trigger::RunOnce, 0, 0, 0, 0, 9, 1},
};
constexpr uint32 DEPENDENT_START[] = {0, 1, 2, 3, 4, 4, 4};
constexpr uint32 DEPENDENTS[] = {DOUBLE, ACCUMULATE, PUBLISH, HALVE};
constexpr OperationPlan OPERATION_PLANS[] = {{0, 1, 0, 1}, {2, 1, 1, 1}, {5, 1, 0, 1}, {7, 1, 0, 1}, {9, 0, 0, 1}};
constexpr uint32 CHANNEL_SLOTS[] = {EXPOSURE, GAIN, TOTAL, LEVEL, HALF, FITTED};

/// Owns the mutable tables of one plan so tests can vary contracts and bounds.
struct Tables final
{
    StaticArray<SlotPlan, SLOT_COUNT> Slots{};
    StaticArray<uint8, usize{SLOT_COUNT} * VALUE_BYTES> Defaults{};
    StaticArray<uint8, usize{2} * VALUE_BYTES> Bounds{};

    explicit Tables(float32 maximumTotal = 1000.0F)
    {
        for (uint32 slot = 0; slot < SLOT_COUNT; ++slot)
        {
            Slots[slot] = { .Contract = slot + 1U, .Offset = slot * VALUE_BYTES, .Bytes = VALUE_BYTES, .NodeCount = 1 };
        }
        Slots[EXPOSURE].HasDefault = true;
        Slots[TOTAL].HasDefault = true;
        Slots[TOTAL].HasBounds = true;
        write(Defaults.GetData(), 1.0F);
        write(Bounds.GetData(), 0.0F);
        write(Bounds.GetData() + VALUE_BYTES, maximumTotal);
    }

    [[nodiscard]] SessionPlan GetPlan() const
    {
        return
        {
            .Schedule = {OPERATIONS, REFERENCES, DEPENDENT_START, DEPENDENTS, SLOT_COUNT},
            .Slots = {Slots.GetData(), Slots.GetSize()},
            .Operations = OPERATION_PLANS,
            .SlotReferences = REFERENCES,
            .ChannelSlots = CHANNEL_SLOTS,
            .Nodes = NODES,
            .Defaults = {Defaults.GetData(), Defaults.GetSize()},
            .Bounds = {Bounds.GetData(), Bounds.GetSize()},
        };
    }

private:
    static void write(uint8* outBytes, float32 value)
    {
        ValueWriter writer({outBytes, VALUE_BYTES});
        REQUIRE(writer.Transfer(value) == true);
    }
};

float32 Decode(BorrowedView<const uint8> bytes, usize index = 0)
{
    float32 value = -1.0F;
    ValueReader reader({bytes.GetDataOrNull() + index * VALUE_BYTES, VALUE_BYTES});
    REQUIRE(reader.Transfer(value) == true);
    return value;
}

template <uint32 Operation>
Status
Call(const Event& event, BorrowedView<const uint8> inputs, BorrowedView<uint8> outOutputs, Trace& inoutTrace) noexcept
{
    float32 first = 0;
    float32 second = 0;
    ValueReader reader(inputs);
    if ((inputs.IsEmpty() == false && reader.Transfer(first) == false) ||
        (Operation == ACCUMULATE && reader.Transfer(second) == false))
    {
        return Fail(Outcome::InvalidInput, "Malformed input.");
    }
    inoutTrace.Report("run", static_cast<float64>(event.Run));
    const float32 result = Operation == DOUBLE       ? first * 2.0F
                           : Operation == ACCUMULATE ? first + second
                           : Operation == HALVE      ? first * 0.5F
                           : Operation == FIT        ? 5.0F
                                                     : first;
    ValueWriter writer(outOutputs);
    return writer.Transfer(result) == true ? Succeed() : Fail(Outcome::Failed, "Invalid output.");
}

constexpr RegistryEntry ENTRIES[] = {
    {VALUE_BYTES, VALUE_BYTES, &Call<DOUBLE>},
    {2 * VALUE_BYTES, VALUE_BYTES, &Call<ACCUMULATE>},
    {VALUE_BYTES, VALUE_BYTES, &Call<PUBLISH>},
    {VALUE_BYTES, VALUE_BYTES, &Call<HALVE>},
    {0, VALUE_BYTES, &Call<FIT>},
};
constexpr Registry REGISTRY = {"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", ENTRIES};

class CountingSink final : public TraceSink
{
public:
    void Write(const TraceRecord&) noexcept override
    {
        ++Count;
    }

    uint32 Count = 0;
};

/// Holds each request until the test answers it, like a worker process.
class ManualExecutor final : public Executor
{
public:
    [[nodiscard]] bool Start(const Request& request, BorrowedView<uint8>, Status&) noexcept override
    {
        Operation = request.Operation;
        Context = request.Context;
        OutputBytes = request.OutputBytes;
        for (usize index = 0; index < request.Inputs.GetSize(); ++index)
        {
            Inputs[index] = request.Inputs[index];
        }
        InputBytes = request.Inputs.GetSize();
        return false;
    }

    void Stop(uint64 run) noexcept override
    {
        Stopped = run;
    }

    /// Evaluate the held request with the registered callback and report it.
    void Answer(Session& inoutSession)
    {
        CountingSink sink;
        Trace trace(sink);
        StaticArray<uint8, VALUE_BYTES> outputs{};
        const Status status = Evaluate(REGISTRY,
                                       Operation,
                                       Context,
                                       {Inputs.GetData(), InputBytes},
                                       {outputs.GetData(), OutputBytes},
                                       trace);
        REQUIRE(inoutSession.Complete(Context.Run, status, {outputs.GetData(), outputs.GetSize()}) == true);
    }

    void Finish(Session& inoutSession)
    {
        while (inoutSession.Advance() == SessionStatus::Waiting)
        {
            Answer(inoutSession);
        }
    }

    uint32 Operation = 0;
    Event Context;
    uint32 OutputBytes = 0;
    StaticArray<uint8, usize{2} * VALUE_BYTES> Inputs{};
    usize InputBytes = 0;
    uint64 Stopped = 0;
};
} // namespace

TEST_CASE("Static replay evaluates dependencies, phases and history in order")
{
    const Tables tables;
    CountingSink sink;
    StaticExecutor executor(REGISTRY, sink);
    Session session;
    REQUIRE(session.Activate(tables.GetPlan(), executor) == SessionStatus::Idle);
    REQUIRE(session.RequestReplay() == true);
    REQUIRE(session.Advance() == SessionStatus::Idle);
    REQUIRE(Decode(session.GetValue(GAIN)) == 2.0F);
    // Two presentations each add the gain once.
    REQUIRE(Decode(session.GetValue(TOTAL)) == 4.0F);
    REQUIRE(Decode(session.GetValue(LEVEL)) == 4.0F);
    REQUIRE(Decode(session.GetValue(HALF)) == 2.0F);
    REQUIRE(Decode(session.GetValue(FITTED)) == 5.0F);
    REQUIRE(sink.Count == session.GetEvaluationCount());
    for (uint32 slot = 0; slot < SLOT_COUNT; ++slot)
    {
        REQUIRE(session.GetSlotState(slot) == State::Ready);
    }
}

TEST_CASE("A deferred worker reaches the same values and evaluation count as the player path")
{
    const Tables tables;
    CountingSink sink;
    StaticExecutor player(REGISTRY, sink);
    Session expected;
    REQUIRE(expected.Activate(tables.GetPlan(), player) == SessionStatus::Idle);
    REQUIRE(expected.RequestReplay() == true);
    REQUIRE(expected.Advance() == SessionStatus::Idle);

    ManualExecutor worker;
    Session session;
    REQUIRE(session.Activate(tables.GetPlan(), worker) == SessionStatus::Idle);
    REQUIRE(session.RequestReplay() == true);
    worker.Finish(session);
    REQUIRE(session.GetEvaluationCount() == expected.GetEvaluationCount());
    for (uint32 slot = 0; slot < SLOT_COUNT; ++slot)
    {
        REQUIRE(Decode(session.GetValue(slot)) == Decode(expected.GetValue(slot)));
    }
}

TEST_CASE("Failures, invalid values and late results keep published values")
{
    const Tables tables(3.0F);
    ManualExecutor worker;
    Session session;
    REQUIRE(session.Activate(tables.GetPlan(), worker) == SessionStatus::Idle);
    worker.Finish(session);
    REQUIRE(session.RequestRun(ACCUMULATE) == true);
    worker.Finish(session);
    REQUIRE(Decode(session.GetValue(TOTAL)) == 2.0F);

    // The second presentation would reach 4, above the declared maximum of 3.
    REQUIRE(session.RequestRun(ACCUMULATE) == true);
    worker.Finish(session);
    REQUIRE(session.GetOperationState(ACCUMULATE) == OperationState::Failed);
    REQUIRE(Decode(session.GetValue(TOTAL)) == 2.0F);
    REQUIRE(session.GetSlotState(TOTAL) == State::Failed);

    REQUIRE(session.RequestRun(DOUBLE) == true);
    REQUIRE(session.Advance() == SessionStatus::Waiting);
    const uint64 run = worker.Context.Run;
    REQUIRE(session.Complete(run + 1, Succeed(), {}) == false);
    // A successful status with missing outputs is a failure.
    REQUIRE(session.Complete(run, Succeed(), {}) == true);
    REQUIRE(session.GetOperationState(DOUBLE) == OperationState::Failed);
    REQUIRE(session.Complete(run, Succeed(), {}) == false);
    REQUIRE(Decode(session.GetValue(GAIN)) == 2.0F);
    REQUIRE(session.Advance() == SessionStatus::Idle);
    REQUIRE(session.GetOperationState(ACCUMULATE) == OperationState::Blocked);

    REQUIRE(session.RequestRetry(DOUBLE) == true);
    worker.Finish(session);
    REQUIRE(session.GetOperationState(DOUBLE) == OperationState::Ready);
}

TEST_CASE("Cancel stops the run and leaves the session usable")
{
    const Tables tables;
    ManualExecutor worker;
    Session session;
    REQUIRE(session.Activate(tables.GetPlan(), worker) == SessionStatus::Idle);
    REQUIRE(session.Advance() == SessionStatus::Waiting);
    const uint64 run = worker.Context.Run;
    REQUIRE(session.Cancel() == true);
    REQUIRE(worker.Stopped == run);
    REQUIRE(session.IsBusy() == false);
    REQUIRE(session.Cancel() == false);
    REQUIRE(session.GetValue(GAIN).IsEmpty() == true);
    REQUIRE(session.RequestRetry(DOUBLE) == true);
    worker.Finish(session);
    REQUIRE(Decode(session.GetValue(GAIN)) == 2.0F);

    // A cancelled presentation publishes nothing and the next one starts afresh.
    REQUIRE(session.RequestRun(ACCUMULATE) == true);
    REQUIRE(session.Advance() == SessionStatus::Waiting);
    REQUIRE(worker.Operation == ACCUMULATE);
    REQUIRE(session.Cancel() == true);
    REQUIRE(Decode(session.GetValue(TOTAL)) == 0.0F);
    REQUIRE(session.RequestRun(ACCUMULATE) == true);
    worker.Finish(session);
    REQUIRE(Decode(session.GetValue(TOTAL)) == 2.0F);
}

TEST_CASE("A reload keeps compatible history and resets changed contracts")
{
    const Tables tables;
    CountingSink sink;
    StaticExecutor executor(REGISTRY, sink);
    Session previous;
    REQUIRE(previous.Activate(tables.GetPlan(), executor) == SessionStatus::Idle);
    REQUIRE(previous.RequestReplay() == true);
    REQUIRE(previous.Advance() == SessionStatus::Idle);

    Session next;
    SECTION("compatible")
    {
        REQUIRE(next.Activate(tables.GetPlan(), executor) == SessionStatus::Idle);
        const uint64 kept = next.Retain(previous);
        REQUIRE((kept & (uint64{1} << TOTAL)) != 0);
        // Authored input values come from the new declaration.
        REQUIRE((kept & (uint64{1} << EXPOSURE)) == 0);
        REQUIRE(next.Advance() == SessionStatus::Idle);
        REQUIRE(next.RequestRun(ACCUMULATE) == true);
        REQUIRE(next.Advance() == SessionStatus::Idle);
        REQUIRE(Decode(next.GetValue(TOTAL)) == 6.0F);
    }
    SECTION("changed contract")
    {
        Tables changed;
        changed.Slots[TOTAL].Contract = 100;
        REQUIRE(next.Activate(changed.GetPlan(), executor) == SessionStatus::Idle);
        REQUIRE((next.Retain(previous) & (uint64{1} << TOTAL)) == 0);
        REQUIRE(Decode(next.GetValue(TOTAL)) == 0.0F);
    }
    SECTION("outside the new bounds")
    {
        const Tables changed(3.0F);
        REQUIRE(next.Activate(changed.GetPlan(), executor) == SessionStatus::Idle);
        REQUIRE((next.Retain(previous) & (uint64{1} << TOTAL)) == 0);
        REQUIRE(Decode(next.GetValue(TOTAL)) == 0.0F);
    }
}

TEST_CASE("Inconsistent plans are rejected before evaluation")
{
    Tables tables;
    CountingSink sink;
    StaticExecutor executor(REGISTRY, sink);
    Session session;
    SECTION("overlapping storage")
    {
        tables.Slots[GAIN].Offset = 0;
    }
    SECTION("layout outside the node table")
    {
        tables.Slots[GAIN].FirstNode = 1;
    }
    SECTION("default outside its bounds")
    {
        tables.Slots[TOTAL].BoundsOffset = VALUE_BYTES;
    }
    REQUIRE(session.Activate(tables.GetPlan(), executor) == SessionStatus::InvalidPlan);
    REQUIRE(session.Advance() == SessionStatus::InvalidPlan);
    REQUIRE(session.RequestRun(DOUBLE) == false);
    REQUIRE(session.GetValue(EXPOSURE).IsEmpty() == true);
}

// tick --Draw(before render, reads history)--> image; Meter(completion, reads image)--> measured.
// history carries measured into the next render. Optional(completion) --> extra.
namespace
{
enum LiveSlot : uint8
{
    TICK,
    HISTORY,
    IMAGE,
    MEASURED,
    EXTRA,
    LIVE_SLOT_COUNT,
};

enum LivePosition : uint8
{
    DRAW,
    METER,
    OPTIONAL,
};

constexpr uint32 LIVE_REFERENCES[] = {TICK, HISTORY, IMAGE, IMAGE, MEASURED, EXTRA};
constexpr variables::Operation LIVE_OPERATIONS[] = {
    {Trigger::BeforeRender, 0, 2, 0, 0, 2, 1},
    {Trigger::Completion, 3, 1, 0, 0, 4, 1},
    {Trigger::Completion, 0, 0, 0, 0, 5, 1},
};
constexpr uint32 LIVE_DEPENDENT_START[] = {0, 1, 2, 3, 3, 3};
constexpr uint32 LIVE_DEPENDENTS[] = {DRAW, DRAW, METER};
constexpr OperationPlan LIVE_OPERATION_PLANS[] = {{0, 2, 0, 1}, {3, 1, 0, 1}, {5, 0, 0, 1}};
constexpr uint32 LIVE_CHANNEL_SLOTS[] = {TICK, HISTORY, IMAGE, MEASURED, EXTRA};
constexpr float32 DEFAULT_HISTORY = 10.0F;

struct LiveTables final
{
    StaticArray<SlotPlan, LIVE_SLOT_COUNT> Slots{};
    StaticArray<uint8, usize{LIVE_SLOT_COUNT} * VALUE_BYTES> Defaults{};

    explicit LiveTables(bool shouldReset = false)
    {
        for (uint32 slot = 0; slot < LIVE_SLOT_COUNT; ++slot)
        {
            Slots[slot] = { .Contract = slot + 1U, .Offset = slot * VALUE_BYTES, .Bytes = VALUE_BYTES, .NodeCount = 1 };
        }
        Slots[TICK].HasDefault = true;
        Slots[HISTORY].HasDefault = true;
        Slots[HISTORY].CarryFrom = MEASURED;
        Slots[HISTORY].ShouldResetOnMissingCarry = shouldReset;
        ValueWriter writer({Defaults.GetData() + usize{HISTORY} * VALUE_BYTES, VALUE_BYTES});
        REQUIRE(writer.Transfer(DEFAULT_HISTORY) == true);
    }

    [[nodiscard]] SessionPlan GetPlan() const
    {
        return
        {
            .Schedule = {LIVE_OPERATIONS, LIVE_REFERENCES, LIVE_DEPENDENT_START, LIVE_DEPENDENTS, LIVE_SLOT_COUNT},
            .Slots = {Slots.GetData(), Slots.GetSize()},
            .Operations = LIVE_OPERATION_PLANS,
            .SlotReferences = LIVE_REFERENCES,
            .ChannelSlots = LIVE_CHANNEL_SLOTS,
            .Nodes = NODES,
            .Defaults = {Defaults.GetData(), Defaults.GetSize()},
            .Bounds = {nullptr, 0},
        };
    }
};

/// Adds one per render and fails the operations the test names.
class LiveExecutor final : public Executor
{
public:
    [[nodiscard]] bool
    Start(const Request& request, BorrowedView<uint8> outOutputs, Status& outStatus) noexcept override
    {
        ++Calls[request.Operation];
        if ((Failing & (uint64{1} << request.Operation)) != 0)
        {
            outStatus = Fail(Outcome::Failed, "Requested by the test.");
            return true;
        }
        const float32 value = request.Operation == DRAW    ? Decode(request.Inputs, 1) + 1.0F
                              : request.Operation == METER ? Decode(request.Inputs) * 2.0F
                                                           : 1.0F;
        ValueWriter writer(outOutputs);
        outStatus = writer.Transfer(value) == true ? Succeed() : Fail(Outcome::Failed, "Invalid output.");
        return true;
    }

    void Stop(uint64) noexcept override {}

    StaticArray<uint32, 3> Calls{};
    uint64 Failing = 0;
};

void RunRender(Session& inoutSession)
{
    REQUIRE(inoutSession.RequestFrame() == true);
    REQUIRE(inoutSession.Advance() == SessionStatus::Idle);
    REQUIRE(inoutSession.RequestRender() == true);
    REQUIRE(inoutSession.Advance() == SessionStatus::Idle);
}

void RunFinish(Session& inoutSession, uint64 operations)
{
    REQUIRE(inoutSession.RequestFinish(operations) == true);
    REQUIRE(inoutSession.Advance() == SessionStatus::Idle);
}

constexpr uint64 METER_ONLY = uint64{1} << METER;
} // namespace

TEST_CASE("A finished result feeds the next render and an undue one changes nothing")
{
    const LiveTables tables;
    LiveExecutor executor;
    Session session;
    REQUIRE(session.Activate(tables.GetPlan(), executor) == SessionStatus::Idle);
    REQUIRE(session.RequestFrame() == false);
    REQUIRE(session.Advance() == SessionStatus::Idle);
    RunRender(session);
    REQUIRE(Decode(session.GetValue(IMAGE)) == DEFAULT_HISTORY + 1.0F);
    REQUIRE(Decode(session.GetValue(HISTORY)) == DEFAULT_HISTORY);
    RunFinish(session, METER_ONLY);
    REQUIRE(Decode(session.GetValue(HISTORY)) == 22.0F);
    REQUIRE(session.GetValue(EXTRA).IsEmpty() == true);
    REQUIRE(session.GetSlotState(EXTRA) == State::Unset);
    RunRender(session);
    REQUIRE(Decode(session.GetValue(IMAGE)) == 23.0F);
    // The read is not due, so the older history stays and nothing evaluates.
    RunFinish(session, 0);
    REQUIRE(executor.Calls[METER] == 1);
    REQUIRE(executor.Calls[OPTIONAL] == 0);
    REQUIRE(Decode(session.GetValue(HISTORY)) == 22.0F);
}

TEST_CASE("A missing result keeps or resets its history")
{
    const bool shouldReset = GENERATE(false, true);
    const LiveTables tables(shouldReset);
    LiveExecutor executor;
    Session session;
    REQUIRE(session.Activate(tables.GetPlan(), executor) == SessionStatus::Idle);
    REQUIRE(session.Advance() == SessionStatus::Idle);
    RunRender(session);
    RunFinish(session, METER_ONLY);
    REQUIRE(Decode(session.GetValue(HISTORY)) == 22.0F);
    SECTION("the producer fails")
    {
        RunRender(session);
        executor.Failing = METER_ONLY;
    }
    SECTION("the render was not admitted")
    {
        executor.Failing = uint64{1} << DRAW;
        RunRender(session);
    }
    RunFinish(session, METER_ONLY);
    REQUIRE(Decode(session.GetValue(HISTORY)) == (shouldReset == true ? DEFAULT_HISTORY : 22.0F));
    // Drawing goes on with the last published value.
    REQUIRE(session.GetValue(IMAGE).IsEmpty() == false);
}

TEST_CASE("Watched changes run their consumers and produced channels are protected")
{
    const Tables tables;
    CountingSink sink;
    StaticExecutor executor(REGISTRY, sink);
    Session session;
    constexpr uint32 WATCHED[] = {EXPOSURE};
    constexpr uint32 PRODUCED[] = {GAIN};
    REQUIRE(session.Change(WATCHED) == false);
    REQUIRE(session.Activate(tables.GetPlan(), executor) == SessionStatus::Idle);
    REQUIRE(session.Advance() == SessionStatus::Idle);
    const uint64 before = session.GetEvaluationCount();
    REQUIRE(session.Change(PRODUCED) == false);
    REQUIRE(session.Change(WATCHED) == true);
    REQUIRE(session.Change(WATCHED) == true);
    REQUIRE(session.RequestFrame() == true);
    REQUIRE(session.Advance() == SessionStatus::Idle);
    // One coalesced Double and one Accumulate.
    REQUIRE(session.GetEvaluationCount() == before + 2);
}

TEST_CASE("A host input runs its consumers and each value names its origin")
{
    const Tables tables;
    CountingSink sink;
    StaticExecutor executor(REGISTRY, sink);
    Session session;
    StaticArray<uint8, VALUE_BYTES> bytes{};
    const auto set = [&](uint32 slot, float32 value) {
        ValueWriter writer({bytes.GetData(), VALUE_BYTES});
        REQUIRE(writer.Transfer(value) == true);
        return session.SetValue(slot, {bytes.GetData(), VALUE_BYTES});
    };
    REQUIRE(set(EXPOSURE, 3.0F) == false);
    REQUIRE(session.Activate(tables.GetPlan(), executor) == SessionStatus::Idle);
    REQUIRE(session.GetSlotRecord(EXPOSURE).Version == 0);
    // Set before the first evaluation, so the default is never evaluated.
    REQUIRE(set(EXPOSURE, 3.0F) == true);
    REQUIRE(session.Advance() == SessionStatus::Idle);
    REQUIRE(session.RequestFrame() == true);
    REQUIRE(session.Advance() == SessionStatus::Idle);
    REQUIRE(Decode(session.GetValue(GAIN)) == 6.0F);
    REQUIRE(session.GetSlotRecord(EXPOSURE).Version == 1);
    REQUIRE(session.GetSlotRecord(EXPOSURE).Writer == NO_WRITER);
    REQUIRE(session.GetSlotRecord(GAIN).Version == 1);
    REQUIRE(session.GetSlotRecord(GAIN).Writer == DOUBLE);
    REQUIRE(session.GetSlotRecord(GAIN).Why == variables::Reason::FirstUse);
    REQUIRE(session.GetSlotRecord(TOTAL).Frame == 1);

    // An equal value starts nothing. A changed one runs its consumer once.
    const uint64 before = session.GetEvaluationCount();
    REQUIRE(set(EXPOSURE, 3.0F) == true);
    REQUIRE(session.RequestRender() == true);
    REQUIRE(session.Advance() == SessionStatus::Idle);
    REQUIRE(session.GetSlotRecord(EXPOSURE).Version == 1);
    REQUIRE(session.GetSlotRecord(LEVEL).Render == 1);
    const uint64 rendered = session.GetEvaluationCount();
    REQUIRE(rendered == before + 2);
    REQUIRE(set(EXPOSURE, 4.0F) == true);
    REQUIRE(session.RequestFrame() == true);
    REQUIRE(session.Advance() == SessionStatus::Idle);
    REQUIRE(Decode(session.GetValue(GAIN)) == 8.0F);
    REQUIRE(session.GetSlotRecord(GAIN).Version == 2);
    REQUIRE(session.GetSlotRecord(GAIN).Why == variables::Reason::Changed);

    // An update settles derived values and presents nothing.
    REQUIRE(set(EXPOSURE, 2.0F) == true);
    REQUIRE(session.RequestUpdate() == true);
    REQUIRE(session.RequestUpdate() == false);
    REQUIRE(session.Advance() == SessionStatus::Idle);
    REQUIRE(Decode(session.GetValue(GAIN)) == 4.0F);
    REQUIRE(session.GetSlotRecord(TOTAL).Frame == 2);
    REQUIRE(set(EXPOSURE, 4.0F) == true);

    // Produced slots, foreign sizes and invalid values are refused and keep the last value.
    REQUIRE(set(GAIN, 1.0F) == false);
    REQUIRE(set(SLOT_COUNT, 1.0F) == false);
    REQUIRE(session.SetValue(EXPOSURE, {bytes.GetData(), 1}) == false);
    constexpr StaticArray<uint8, VALUE_BYTES> INFINITE{0, 0, 0x80, 0x7F};
    REQUIRE(session.SetValue(EXPOSURE, {INFINITE.GetData(), VALUE_BYTES}) == false);
    REQUIRE(Decode(session.GetValue(EXPOSURE)) == 4.0F);
    REQUIRE(session.GetSlotRecord(SLOT_COUNT).Version == 0);
}

TEST_CASE("One accumulating render completes once per sample")
{
    const Tables tables;
    StaticExecutor executor(REGISTRY);
    Session session;
    REQUIRE(session.Reopen() == false);
    REQUIRE(session.Activate(tables.GetPlan(), executor) == SessionStatus::Idle);
    REQUIRE(session.Advance() == SessionStatus::Idle);
    REQUIRE(session.Reopen() == false);
    REQUIRE(session.RequestFrame() == true);
    REQUIRE(session.Advance() == SessionStatus::Idle);
    REQUIRE(session.RequestRender() == true);
    REQUIRE(session.Advance() == SessionStatus::Idle);
    REQUIRE(session.RequestFinish() == true);
    REQUIRE(session.Reopen() == false);
    REQUIRE(session.Advance() == SessionStatus::Idle);
    const uint64 half = session.GetSlotRecord(HALF).Version;
    const uint64 level = session.GetSlotRecord(LEVEL).Version;
    REQUIRE(half == 1);

    // Without another sample the completion is stale.
    REQUIRE(session.RequestFinish() == true);
    REQUIRE(session.Advance() == SessionStatus::Idle);
    REQUIRE(session.GetSlotRecord(HALF).Version == half);
    REQUIRE(session.Reopen() == true);
    REQUIRE(session.RequestFinish() == true);
    REQUIRE(session.Advance() == SessionStatus::Idle);
    REQUIRE(session.GetSlotRecord(HALF).Version == half + 1);
    REQUIRE(session.GetSlotRecord(LEVEL).Version == level);
}

TEST_CASE("A World switch keeps only the slots it names")
{
    const Tables tables;
    StaticExecutor executor(REGISTRY);
    Session previous;
    REQUIRE(previous.Activate(tables.GetPlan(), executor) == SessionStatus::Idle);
    REQUIRE(previous.RequestReplay() == true);
    REQUIRE(previous.Advance() == SessionStatus::Idle);
    Session next;
    REQUIRE(next.Activate(tables.GetPlan(), executor) == SessionStatus::Idle);
    REQUIRE(next.Retain(previous, uint64{1} << GAIN) == uint64{1} << GAIN);
    REQUIRE(Decode(next.GetValue(TOTAL)) == 0.0F);
    // The earlier activation is untouched.
    REQUIRE(Decode(previous.GetValue(TOTAL)) == 4.0F);
}

TEST_CASE("Carry plans name an initialized slot of equal size")
{
    LiveTables tables;
    LiveExecutor executor;
    Session session;
    SECTION("unknown source")
    {
        tables.Slots[HISTORY].CarryFrom = LIVE_SLOT_COUNT;
    }
    SECTION("no default")
    {
        tables.Slots[HISTORY].HasDefault = false;
    }
    REQUIRE(session.Activate(tables.GetPlan(), executor) == SessionStatus::InvalidPlan);
}
