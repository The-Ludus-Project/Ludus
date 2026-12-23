#include <ludus/runtime/render_callbacks/session.hpp>

#include <catch2/catch_test_macros.hpp>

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
