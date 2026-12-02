#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/network/core/link_simulator.h>
#include <ludus/network/replication/latency.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::network;
using namespace ludus::foundation::time;
using ludus::foundation::MakeSpan;
using ludus::foundation::Sort;

constexpr PredictionInput MOVE_LEFT = 0;
constexpr PredictionInput STOP = 1;
constexpr PredictionInput MOVE_RIGHT = 2;
constexpr uint32 START_POSITION = 256;
constexpr uint32 STOP_TICK = 32;
constexpr uint32 RESUME_TICK = 40;
constexpr uint32 REVERSAL_TICK = 48;
constexpr uint32 SETTLE_TICK = 80;
constexpr uint32 ROUTE_TICKS = 96;
constexpr uint16 INTENT_KIND = 1;
constexpr uint16 CHECKPOINT_KIND = 2;
constexpr uint8 TICK_WORD_BITS = 32;

using TimingSamples = StaticArray<uint64, ROUTE_TICKS>;
using AuthorityTrace = StaticArray<ReplicationState, ROUTE_TICKS + 1>;

ReplicationState SimulateMovement(const void*, uint32, const ReplicationState& previous, PredictionInput input) noexcept
{
    return {{previous[0] + input - STOP, input}};
}

PredictionInput GetLocalIntent(uint32 tick)
{
    if (tick < STOP_TICK || (tick >= RESUME_TICK && tick < REVERSAL_TICK))
    {
        return MOVE_RIGHT;
    }
    if (tick >= REVERSAL_TICK && tick < SETTLE_TICK)
    {
        return MOVE_LEFT;
    }
    return STOP;
}

uint32 MeasureDistance(uint32 left, uint32 right)
{
    return left >= right ? left - right : right - left;
}

struct PredictionMetrics final
{
    uint32 InputError = 0;
    uint32 TotalCorrection = 0;
    uint32 PeakCorrection = 0;
    uint32 LongestCorrectionRun = 0;
    uint32 CurrentCorrectionRun = 0;
    uint32 ResimulatedTicks = 0;
    TimingSamples Durations{};
};

struct PredictionFrame final
{
    uint32 ClockTick;
    uint32 Acknowledgement;
    PredictionInput LocalIntent;
    PredictionInput PreviousLocalIntent;
};

struct PolicyRun final
{
    InputPrediction Predictor{{nullptr, SimulateMovement}};
    PredictionMetrics Metrics;

    PredictionInput Step(const PredictionFrame& frame, const ReplicationState& checkpoint, bool shouldConfirmChange)
    {
        const uint32 previousPosition = Predictor.GetState()[0];
        const uint64 started = NowTicks();
        const PredictionInput estimate = shouldConfirmChange == true && frame.LocalIntent != frame.PreviousLocalIntent
                                             ? checkpoint[1]
                                             : frame.LocalIntent;
        const ReconciliationResult result = Predictor.Reconcile(frame.Acknowledgement, checkpoint);
        const uint32 correctedPosition = Predictor.GetState()[0];
        const bool hasPredicted = Predictor.Predict(frame.ClockTick, estimate);
        const uint64 finished = NowTicks();
        REQUIRE(hasPredicted);
        REQUIRE(result.Status != ReconciliationStatus::HistoryExpired);
        REQUIRE(result.Status != ReconciliationStatus::AwaitingAuthority);

        Metrics.Durations[frame.ClockTick - 1] = finished - started;
        Metrics.ResimulatedTicks += result.ResimulatedTicks;
        const uint32 correction = MeasureDistance(previousPosition, correctedPosition);
        Metrics.TotalCorrection += correction;
        if (correction > Metrics.PeakCorrection)
        {
            Metrics.PeakCorrection = correction;
        }
        Metrics.CurrentCorrectionRun = correction != 0 ? Metrics.CurrentCorrectionRun + 1 : 0;
        if (Metrics.CurrentCorrectionRun > Metrics.LongestCorrectionRun)
        {
            Metrics.LongestCorrectionRun = Metrics.CurrentCorrectionRun;
        }
        return estimate;
    }
};

void SendWords(LinkSimulator& inoutLink, uint32 tick, Channel lane, uint16 kind, BorrowedView<const uint32> words)
{
    constexpr usize MAX_TRACE_WORDS = 2;
    constexpr usize TRACE_PAYLOAD_BYTES = MAX_TRACE_WORDS * sizeof(uint32);
    StaticArray<uint8, TRACE_PAYLOAD_BYTES> payload{};
    BitWriter writer{MakeSpan(payload)};
    for (const uint32 word : words)
    {
        REQUIRE(writer.WriteBits(word, TICK_WORD_BITS) == WireStatus::Ok);
    }
    OwnedMessage packet;
    REQUIRE(EncodeMessage({ .Lane = lane, .Kind = kind, .Session = 1, .Sequence = tick },
                          {payload.GetData(), writer.GetByteCount()},
                          packet.Bytes,
                          packet.Size) == WireStatus::Ok);
    const LinkStatus sent = inoutLink.Send(tick, packet.GetBytes());
    REQUIRE((sent == LinkStatus::Ok || sent == LinkStatus::Dropped));
}

struct AuthoritativeInput final
{
    PredictionInput Intent = STOP;

    void ReceiveDue(LinkSimulator& inoutLink, uint32 tick)
    {
        OwnedMessage packet;
        LinkStatus result;
        while ((result = inoutLink.Receive(tick, packet)) == LinkStatus::Ok)
        {
            MessageView decoded;
            REQUIRE(DecodeMessage(packet.GetBytes(), decoded) == WireStatus::Ok);
            uint32 intent = 0;
            BitReader reader{decoded.Payload};
            if (decoded.Header.Session == 1 && decoded.Header.Lane == Channel::Input &&
                decoded.Header.Kind == INTENT_KIND && decoded.Header.Sequence == tick &&
                reader.ReadBits(TICK_WORD_BITS, intent) == WireStatus::Ok && intent <= MOVE_RIGHT &&
                decoded.Payload.size() == sizeof(intent))
            {
                Intent = intent;
            }
        }
        REQUIRE(result == LinkStatus::Empty);
    }
};

void ReceiveCheckpoints(LinkSimulator& inoutLink,
                        uint32 clockTick,
                        uint32& inoutAcknowledgement,
                        ReplicationState& inoutCheckpoint)
{
    OwnedMessage packet;
    LinkStatus result;
    while ((result = inoutLink.Receive(clockTick, packet)) == LinkStatus::Ok)
    {
        MessageView decoded;
        REQUIRE(DecodeMessage(packet.GetBytes(), decoded) == WireStatus::Ok);
        REQUIRE(decoded.Header.Session == 1);
        REQUIRE(decoded.Header.Lane == Channel::Snapshot);
        REQUIRE(decoded.Header.Kind == CHECKPOINT_KIND);
        REQUIRE(decoded.Header.Sequence < clockTick);
        if (decoded.Header.Sequence > inoutAcknowledgement)
        {
            BitReader reader{decoded.Payload};
            REQUIRE(reader.ReadBits(TICK_WORD_BITS, inoutCheckpoint[0]) == WireStatus::Ok);
            REQUIRE(reader.ReadBits(TICK_WORD_BITS, inoutCheckpoint[1]) == WireStatus::Ok);
            inoutAcknowledgement = decoded.Header.Sequence;
        }
    }
    REQUIRE(result == LinkStatus::Empty);
}

void ReportMetrics(const char* policy, PredictionMetrics& inoutMetrics)
{
    constexpr usize PERCENTILE = 95;
    constexpr usize PERCENT = 100;
    Sort(inoutMetrics.Durations.GetData(), inoutMetrics.Durations.GetSize(), [](uint64 left, uint64 right) {
        return left < right;
    });
    const uint64 percentile = inoutMetrics.Durations[(ROUTE_TICKS * PERCENTILE + PERCENT - 1) / PERCENT - 1];
    INFO(policy << " input error=" << inoutMetrics.InputError << " total correction=" << inoutMetrics.TotalCorrection
                << " peak correction=" << inoutMetrics.PeakCorrection
                << " longest correction run=" << inoutMetrics.LongestCorrectionRun
                << " resimulated ticks=" << inoutMetrics.ResimulatedTicks << " CPU p95 ns=" << percentile);
    CHECK(inoutMetrics.ResimulatedTicks > 0);
}
} // namespace

TEST_CASE("Owner prediction replays through loss and jitter against a common authority", "[network][latency]")
{
    const ReplicationState initial{{START_POSITION, STOP}};
    PolicyRun holdLast;
    PolicyRun candidate;
    holdLast.Predictor.Reset(0, initial);
    candidate.Predictor.Reset(0, initial);
    AuthorityTrace server{};
    server[0] = initial;
    LinkSimulator inputs;
    LinkSimulator checkpoints;
    REQUIRE(inputs.Reset({ .JitterUs = 1, .LossPerTenThousand = 1750, .Seed = 71 }) == LinkStatus::Ok);
    REQUIRE(checkpoints.Reset(
    {
        .DelayUs = 1,
        .JitterUs = 5,
        .LossPerTenThousand = 1800,
        .DuplicatePerTenThousand = 800,
        .Seed = 9,
    }) == LinkStatus::Ok);
    AuthoritativeInput accepted;
    PredictionInput previousLocalIntent = STOP;
    uint32 acknowledgement = 0;
    ReplicationState checkpoint = initial;
    for (uint32 tick = 1; tick <= ROUTE_TICKS; ++tick)
    {
        ReceiveCheckpoints(checkpoints, tick, acknowledgement, checkpoint);
        REQUIRE(checkpoint == server[acknowledgement]);
        const PredictionInput localIntent = GetLocalIntent(tick);
        // Thanks to Diler, Dalil and Mota, Hybrid Prediction for Games' Rollback Netcode
        // (SIGGRAPH '22 Posters, sections 3–5, https://doi.org/10.1145/3532719.3543199).
        // Compare repeat-last-input with a one-tick confirmation of a local change.
        const PredictionFrame frame
        {
            .ClockTick = tick,
            .Acknowledgement = acknowledgement,
            .LocalIntent = localIntent,
            .PreviousLocalIntent = previousLocalIntent,
        };
        const PredictionInput held = holdLast.Step(frame, checkpoint, false);
        const PredictionInput estimate = candidate.Step(frame, checkpoint, true);
        previousLocalIntent = localIntent;

        SendWords(inputs, tick, Channel::Input, INTENT_KIND, {&localIntent, 1});
        accepted.ReceiveDue(inputs, tick);
        server[tick] = SimulateMovement(nullptr, tick, server[tick - 1], accepted.Intent);
        holdLast.Metrics.InputError += MeasureDistance(held, accepted.Intent);
        candidate.Metrics.InputError += MeasureDistance(estimate, accepted.Intent);
        SendWords(checkpoints, tick, Channel::Snapshot, CHECKPOINT_KIND, {server[tick].GetData(), 2});
    }
    REQUIRE(inputs.GetCounters().Dropped > 0);
    REQUIRE(checkpoints.GetCounters().Dropped > 0);
    REQUIRE(checkpoints.GetCounters().Duplicated > 0);

    for (uint32 clockTick = ROUTE_TICKS + 1; clockTick <= ROUTE_TICKS + MAX_PREDICTION_HISTORY_TICKS; ++clockTick)
    {
        ReceiveCheckpoints(checkpoints, clockTick, acknowledgement, checkpoint);
    }
    REQUIRE(acknowledgement == ROUTE_TICKS);
    CHECK(holdLast.Predictor.GetState()[0] == checkpoint[0]);
    CHECK(candidate.Predictor.GetState()[0] == checkpoint[0]);
    REQUIRE(holdLast.Predictor.Reconcile(acknowledgement, checkpoint).Status == ReconciliationStatus::Applied);
    REQUIRE(candidate.Predictor.Reconcile(acknowledgement, checkpoint).Status == ReconciliationStatus::Applied);
    CHECK(holdLast.Predictor.GetAcknowledgedTick() == ROUTE_TICKS);
    CHECK(candidate.Predictor.GetAcknowledgedTick() == ROUTE_TICKS);
    CHECK(holdLast.Predictor.GetState() == server[ROUTE_TICKS]);
    CHECK(candidate.Predictor.GetState() == server[ROUTE_TICKS]);
    ReportMetrics("Hold last local intent", holdLast.Metrics);
    ReportMetrics("One-tick confirmation candidate", candidate.Metrics);
}

TEST_CASE("Owner prediction suspends after an input gap and resumes at authority", "[network][latency]")
{
    const ReplicationState initial{{START_POSITION, STOP}};
    InputPrediction prediction{{nullptr, SimulateMovement}};
    CHECK_FALSE(prediction.Predict(1, MOVE_RIGHT));
    prediction.Reset(0, initial);
    CHECK_FALSE(prediction.Predict(2, MOVE_RIGHT));
    for (uint32 tick = 1; tick <= MAX_PREDICTION_HISTORY_TICKS + 1; ++tick)
    {
        REQUIRE(prediction.Predict(tick, MOVE_RIGHT));
    }
    const ReconciliationResult atCapacity = prediction.Reconcile(1, initial);
    REQUIRE(atCapacity.Status == ReconciliationStatus::Applied);
    CHECK(atCapacity.ResimulatedTicks == MAX_PREDICTION_HISTORY_TICKS);
    CHECK(prediction.GetState()[0] == START_POSITION + MAX_PREDICTION_HISTORY_TICKS);
    REQUIRE(prediction.Predict(MAX_PREDICTION_HISTORY_TICKS + 2, MOVE_LEFT));
    constexpr uint32 SUBMITTED_TICK = MAX_PREDICTION_HISTORY_TICKS + 4;
    REQUIRE(prediction.Predict(SUBMITTED_TICK - 1, MOVE_LEFT));
    REQUIRE(prediction.Predict(SUBMITTED_TICK, MOVE_LEFT));

    const ReconciliationResult expired = prediction.Reconcile(2, initial);
    CHECK(expired.Status == ReconciliationStatus::HistoryExpired);
    CHECK(expired.ResimulatedTicks == 0);
    CHECK(prediction.GetStateTick() == 2);
    CHECK(prediction.GetState() == initial);
    CHECK_FALSE(prediction.Predict(SUBMITTED_TICK + 1, MOVE_RIGHT));
    CHECK(prediction.Reconcile(1, {{0}}).Status == ReconciliationStatus::Ignored);
    CHECK(prediction.GetState() == initial);
    CHECK(prediction.Reconcile(SUBMITTED_TICK - 1, initial).Status == ReconciliationStatus::AwaitingAuthority);
    CHECK_FALSE(prediction.Predict(SUBMITTED_TICK, MOVE_RIGHT));
    CHECK(prediction.Reconcile(SUBMITTED_TICK, initial).Status == ReconciliationStatus::Applied);
    CHECK(prediction.Predict(SUBMITTED_TICK + 1, MOVE_RIGHT));
    CHECK(prediction.GetState()[0] == START_POSITION + 1);
    constexpr uint32 FINAL_TICK = ~uint32{0};
    prediction.Reset(FINAL_TICK - 1, initial);
    CHECK(prediction.Predict(FINAL_TICK, MOVE_RIGHT));
    CHECK_FALSE(prediction.Predict(0, MOVE_LEFT));
    CHECK(prediction.Reconcile(FINAL_TICK, initial).Status == ReconciliationStatus::Applied);
    CHECK(prediction.GetState() == initial);
}

TEST_CASE("Server rewind requires exact history and server-owned eligibility", "[network][latency]")
{
    ReplicationHistory server;
    const ReplicationId target{0, 1};
    constexpr uint32 NOW_TICK = MAX_REWIND_AGE_TICKS + 5;
    for (uint32 tick = 1; tick <= NOW_TICK; ++tick)
    {
        REQUIRE(server.Record({ .Id = target, .Type = 1, .Tick = tick, .State = {{tick}}, .View = 1 }));
    }
    ReplicationSample rewind{ .Id = target, .Tick = NOW_TICK };
    const uint32 oldest = NOW_TICK - MAX_REWIND_AGE_TICKS;
    CHECK_FALSE(server.ReadRewind(target, NOW_TICK, oldest, MAX_REWIND_AGE_TICKS, false, rewind));
    CHECK_FALSE(server.ReadRewind({target.Slot, 2}, NOW_TICK, oldest, MAX_REWIND_AGE_TICKS, true, rewind));
    CHECK_FALSE(server.ReadRewind(target, NOW_TICK, oldest, 0, true, rewind));
    CHECK_FALSE(server.ReadRewind(target, NOW_TICK, NOW_TICK + 1, MAX_REWIND_AGE_TICKS, true, rewind));
    CHECK_FALSE(server.ReadRewind(target, NOW_TICK, oldest - 1, MAX_REWIND_AGE_TICKS + 1, true, rewind));
    CHECK(rewind.Tick == NOW_TICK);
    REQUIRE(server.ReadRewind(target, NOW_TICK, oldest, MAX_REWIND_AGE_TICKS, true, rewind));
    CHECK(rewind.State[0] == oldest);
    CHECK_FALSE(server.Record({ .Id = target, .Type = 1, .Tick = NOW_TICK, .View = 1 }));
    const ReplicationId replacement{target.Slot, target.Generation + 1};
    REQUIRE(server.Record({ .Id = replacement, .Type = 1, .Tick = NOW_TICK + 1, .View = 1 }));
    CHECK_FALSE(server.ReadRewind(target, NOW_TICK + 1, NOW_TICK, MAX_REWIND_AGE_TICKS, true, rewind));
    CHECK_FALSE(server.ReadRewind(replacement, NOW_TICK + 1, NOW_TICK, MAX_REWIND_AGE_TICKS, true, rewind));
    REQUIRE(server.ReadRewind(replacement, NOW_TICK + 1, NOW_TICK + 1, 0, true, rewind));
    CHECK(rewind.Id == replacement);
}

TEST_CASE("Presentation underflow holds after a sparse history interval", "[network][latency]")
{
    ReplicationHistory history;
    const ReplicationId id{0, 1};
    constexpr uint32 EARLIER_TICK = 10;
    constexpr uint32 LATER_TICK = EARLIER_TICK + 2;
    const ReplicationSample earlier{ .Id = id, .Type = 1, .Tick = EARLIER_TICK, .State = {{EARLIER_TICK}}, .View = 1 };
    const ReplicationSample later{ .Id = id, .Type = 1, .Tick = LATER_TICK, .State = {{LATER_TICK}}, .View = 1 };
    REQUIRE(history.Record(earlier));
    REQUIRE(history.Record(later));
    CHECK_FALSE(history.Record(earlier));
    ReplicationPresentation presentation;
    REQUIRE(history.ReadPresentation(EARLIER_TICK + 1, presentation) == PresentationStatus::Interpolated);
    CHECK(presentation.Earlier.Tick == EARLIER_TICK);
    CHECK(presentation.Later.Tick == LATER_TICK);
    CHECK(presentation.Fraction == 0.5);
    REQUIRE(history.ReadPresentation(LATER_TICK, presentation) == PresentationStatus::Exact);
    CHECK(presentation.Earlier.State == later.State);
    REQUIRE(history.ReadPresentation(LATER_TICK + 1, presentation) == PresentationStatus::Underflow);
    CHECK(presentation.Earlier.Tick == LATER_TICK);
    CHECK(presentation.Later.Tick == LATER_TICK);
    CHECK(presentation.Fraction == 0);
    CHECK(history.ReadPresentation(-1, presentation) == PresentationStatus::Unavailable);
    CHECK(presentation.Earlier.Tick == LATER_TICK);
    ReplicationSample missing = later;
    CHECK_FALSE(history.ReadRewind(id, LATER_TICK, EARLIER_TICK + 1, MAX_REWIND_AGE_TICKS, true, missing));
    CHECK(missing.Tick == LATER_TICK);
}
