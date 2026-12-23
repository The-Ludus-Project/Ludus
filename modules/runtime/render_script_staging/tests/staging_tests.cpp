#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/runtime/render_script_staging/staging.hpp>

#include <cstring>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
using namespace ludus::runtime::render_script_staging;

constexpr uint32 EXPOSURE = 1;
constexpr uint32 SAMPLES = 2;
constexpr uint32 AUTO_EXPOSURE = 3;
constexpr uint32 TABLE = 10;
constexpr uint32 SNAPSHOT = 11;
constexpr uint32 TABLE_RESOURCE = 4;
constexpr uint32 IMAGE_RESOURCE = 5;
constexpr uint32 PARTIAL_RESOURCE = 6;
constexpr uint32 SUM_RESOURCE = 7;
constexpr uint32 PARTIALS = 20;
constexpr uint32 SUM = 21;
constexpr uint32 LUMINANCE = 30;
constexpr usize TABLE_RECORDS = 8;
constexpr usize TABLE_FIELDS = 2;
constexpr usize RECORD_BYTES = TABLE_FIELDS * WORD_BYTES;
constexpr usize TABLE_BYTES = TABLE_RECORDS * RECORD_BYTES;
constexpr usize SNAPSHOT_OFFSET = TABLE_BYTES;
constexpr usize SNAPSHOT_RECORDS = 4;
constexpr usize RESOURCE_BYTES = TABLE_BYTES + SNAPSHOT_RECORDS * RECORD_BYTES;
constexpr usize BATCH_BYTES = 4 * RECORD_BYTES;
constexpr float64 AUTHORED_EXPOSURE = 1.5;
constexpr float64 AUTHORED_KEY = 0.25;
constexpr uint32 VIEW = 1;
constexpr uint32 OTHER_VIEW = 2;
constexpr uint32 GENERATION = 1;

constexpr ValueType TABLE_LAYOUT[] = {ValueType::Float32, ValueType::UInt32};
constexpr uint32 SUM_READS[] = {IMAGE_RESOURCE};
constexpr uint32 FINAL_READS[] = {PARTIAL_RESOURCE};

struct Plan
{
    StaticArray<InputDeclaration, 3> Inputs{{
        {EXPOSURE, ValueType::Float32, HostType::Float32, Conversion::Exact, AUTHORED_EXPOSURE, Producer::Host, false},
        {SAMPLES, ValueType::UInt32, HostType::UInt32, Conversion::Exact, 1, Producer::Host, true},
        {AUTO_EXPOSURE,
         ValueType::Float32,
         HostType::Float64,
         Conversion::RoundToNearest,
         AUTHORED_KEY,
         Producer::Feedback,
         false},
    }};
    StaticArray<RangeDeclaration, 2> Ranges{{
        {TABLE, TABLE_RESOURCE, RESOURCE_BYTES, 0, TABLE_RECORDS, {TABLE_LAYOUT, TABLE_FIELDS}, true, true},
        {SNAPSHOT,
         TABLE_RESOURCE,
         RESOURCE_BYTES,
         SNAPSHOT_OFFSET,
         SNAPSHOT_RECORDS,
         {TABLE_LAYOUT, TABLE_FIELDS},
         false,
         false},
    }};
    StaticArray<BranchDeclaration, 2> Branches{{
        {PARTIALS, {SUM_READS, 1}, PARTIAL_RESOURCE},
        {SUM, {FINAL_READS, 1}, SUM_RESOURCE},
    }};
    StaticArray<FeedbackDeclaration, 1> Feedback{{
        {LUMINANCE, SUM, AUTO_EXPOSURE, HostType::Float64, ResetPolicy::RestoreInitial},
    }};
    [[nodiscard]] PlanDescription Get(usize batchBytes = BATCH_BYTES) const noexcept
    {
        return {{Inputs.GetData(), Inputs.GetSize()},
                {Ranges.GetData(), Ranges.GetSize()},
                {Branches.GetData(), Branches.GetSize()},
                {Feedback.GetData(), Feedback.GetSize()},
                batchBytes};
    }
};

struct Record
{
    float32 Weight = 0;
    uint32 Index = 0;
};
static_assert(sizeof(Record) == RECORD_BYTES);

BorrowedView<const uint8> GetBytes(const Record* records, usize count) noexcept
{
    return {reinterpret_cast<const uint8*>(records), count * sizeof(Record)};
}

float32 ToFloat(uint32 bits) noexcept
{
    float32 value = 0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

const StagedInput& Find(const Stage& stage, uint32 input) noexcept
{
    for (const StagedInput& staged : stage.Inputs)
    {
        if (staged.Input == input)
        {
            return staged;
        }
    }
    LUDUS_FATAL("Missing staged input");
}

Status CommitEmpty(Stager& inoutStager, uint32 view, uint32 render, Stage& outStage) noexcept
{
    const Status begun = inoutStager.Begin(view, render);
    return begun == Status::Ready ? inoutStager.Commit(outStage) : begun;
}
} // namespace

TEST_CASE("A plan rejects duplicate producers, cycles, missing branches and undeclared conversions",
          "[render-scripts][staging]")
{
    Stager stager;
    Plan plan;
    REQUIRE(stager.Compile(plan.Get(), GENERATION) == Status::Ready);

    SECTION("an overlapping range is a second producer")
    {
        plan.Ranges[1].Offset = TABLE_BYTES - RECORD_BYTES;
        CHECK(stager.Compile(plan.Get(), GENERATION + 1) == Status::Conflict);
    }
    SECTION("a branch cannot write a staged resource")
    {
        plan.Branches[1].Result = TABLE_RESOURCE;
        CHECK(stager.Compile(plan.Get(), GENERATION + 1) == Status::Conflict);
    }
    SECTION("a branch cannot read its own or a later result")
    {
        plan.Branches[0].Reads = {&plan.Branches[1].Result, 1};
        CHECK(stager.Compile(plan.Get(), GENERATION + 1) == Status::Cycle);
    }
    SECTION("feedback names a declared branch")
    {
        plan.Feedback[0].Branch = SUM + 1;
        CHECK(stager.Compile(plan.Get(), GENERATION + 1) == Status::MissingBranch);
    }
    SECTION("feedback cannot target a host-written input")
    {
        plan.Feedback[0].Input = EXPOSURE;
        CHECK(stager.Compile(plan.Get(), GENERATION + 1) == Status::Conflict);
    }
    SECTION("rounding is declarable only from Float64 to Float32")
    {
        plan.Inputs[1].Convert = Conversion::RoundToNearest;
        CHECK(stager.Compile(plan.Get(), GENERATION + 1) == Status::InvalidPlan);
    }
    SECTION("a misaligned range is rejected")
    {
        plan.Ranges[1].Offset = SNAPSHOT_OFFSET + WORD_BYTES;
        CHECK(stager.Compile(plan.Get(), GENERATION + 1) == Status::InvalidPlan);
    }
    SECTION("the batch budget is bounded")
    {
        CHECK(stager.Compile(plan.Get(MAX_BATCH_BYTES + 1), GENERATION + 1) == Status::Capacity);
    }
    SECTION("an older generation is stale")
    {
        CHECK(stager.Compile(plan.Get(), GENERATION) == Status::Stale);
    }
    // Every failure above preserves the accepted plan.
    Stage stage;
    REQUIRE(CommitEmpty(stager, VIEW, 1, stage) == Status::Ready);
    CHECK(stage.Generation == GENERATION);
    CHECK(ToFloat(Find(stage, EXPOSURE).Bits) == static_cast<float32>(AUTHORED_EXPOSURE));
}

TEST_CASE("Per-view inputs carry versions and explicit conversions", "[render-scripts][staging]")
{
    Stager stager;
    const Plan plan;
    REQUIRE(stager.Compile(plan.Get(), GENERATION) == Status::Ready);
    Stage stage;

    REQUIRE(stager.Begin(VIEW, 1) == Status::Ready);
    REQUIRE(stager.WriteInput(EXPOSURE, {HostType::Float32, 2}, 1) == Status::Ready);
    REQUIRE(stager.Commit(stage) == Status::Ready);
    CHECK(ToFloat(Find(stage, EXPOSURE).Bits) == 2);
    CHECK(Find(stage, EXPOSURE).Version == 1);
    CHECK(Find(stage, EXPOSURE).IsChanged == true);
    CHECK(stage.HasInputChanges == true);
    // Exposure is applied after accumulation, so changing it keeps the samples.
    CHECK(stage.ShouldResetSamples == false);

    REQUIRE(stager.Begin(OTHER_VIEW, 1) == Status::Ready);
    REQUIRE(stager.WriteInput(EXPOSURE, {HostType::Float32, 0.5}, 1) == Status::Ready);
    REQUIRE(stager.Commit(stage) == Status::Ready);
    CHECK(ToFloat(Find(stage, EXPOSURE).Bits) == 0.5F);

    REQUIRE(CommitEmpty(stager, VIEW, 2, stage) == Status::Ready);
    CHECK(ToFloat(Find(stage, EXPOSURE).Bits) == 2);
    CHECK(stage.HasInputChanges == false);
    CHECK(stager.GetReport().CleanRenders == 1);

    SECTION("a write without a version is rejected")
    {
        REQUIRE(stager.Begin(VIEW, 3) == Status::Ready);
        CHECK(stager.WriteInput(EXPOSURE, {HostType::Float32, 3}, 0) == Status::MissingVersion);
        CHECK(stager.Commit(stage) == Status::MissingVersion);
    }
    SECTION("an old version is stale")
    {
        REQUIRE(stager.Begin(VIEW, 3) == Status::Ready);
        CHECK(stager.WriteInput(EXPOSURE, {HostType::Float32, 3}, 1) == Status::Stale);
        CHECK(stager.Commit(stage) == Status::Stale);
    }
    SECTION("the host type must match the declaration")
    {
        REQUIRE(stager.Begin(VIEW, 3) == Status::Ready);
        CHECK(stager.WriteInput(EXPOSURE, {HostType::Float64, 3}, 2) == Status::InvalidValue);
        CHECK(stager.Commit(stage) == Status::InvalidValue);
    }
    SECTION("an exact conversion refuses rounding and integers stay integral")
    {
        REQUIRE(stager.Begin(VIEW, 3) == Status::Ready);
        CHECK(stager.WriteInput(SAMPLES, {HostType::UInt32, 1.5}, 1) == Status::InvalidValue);
        CHECK(stager.Commit(stage) == Status::InvalidValue);
        uint32 bits = 0;
        float64 error = 0;
        CHECK(ConvertValue({HostType::Float64, 0.1},
                           HostType::Float64,
                           ValueType::Float32,
                           Conversion::Exact,
                           bits,
                           error) == Status::InvalidValue);
        REQUIRE(ConvertValue({HostType::Float64, 0.1},
                             HostType::Float64,
                             ValueType::Float32,
                             Conversion::RoundToNearest,
                             bits,
                             error) == Status::Ready);
        CHECK(ToFloat(bits) == 0.1F);
        CHECK(error > 0);
        CHECK(ConvertValue({HostType::Float64, 1e300},
                           HostType::Float64,
                           ValueType::Float32,
                           Conversion::RoundToNearest,
                           bits,
                           error) == Status::InvalidValue);
    }
    // The rejected batch kept the accepted value and version.
    REQUIRE(stager.Begin(VIEW, 4) == Status::Ready);
    REQUIRE(stager.WriteInput(EXPOSURE, {HostType::Float32, 4}, 2) == Status::Ready);
    REQUIRE(stager.Commit(stage) == Status::Ready);
    CHECK(Find(stage, EXPOSURE).Version == 2);
    CHECK(ToFloat(Find(stage, EXPOSURE).Bits) == 4);
}

TEST_CASE("Range writes are read/modify/write versions copied before return", "[render-scripts][staging]")
{
    Stager stager;
    const Plan plan;
    REQUIRE(stager.Compile(plan.Get(), GENERATION) == Status::Ready);
    Stage stage;
    StaticArray<Record, 2> records{{{0.5F, 3}, {0.25F, 4}}};

    REQUIRE(stager.Begin(VIEW, 1) == Status::Ready);
    REQUIRE(stager.WriteRange(TABLE, 2, GetBytes(records.GetData(), records.GetSize()), 0) == Status::Ready);
    // The stager owns a copy; the caller can reuse its storage at once.
    records[0].Weight = -1;
    REQUIRE(stager.Commit(stage) == Status::Ready);
    REQUIRE(stage.Ranges.GetSize() == 1);
    const StagedRange& staged = stage.Ranges[0];
    CHECK(staged.Resource == TABLE_RESOURCE);
    CHECK(staged.Offset == 2 * RECORD_BYTES);
    CHECK(staged.Bytes == 2 * RECORD_BYTES);
    CHECK(staged.Version == 1);
    Record copied;
    std::memcpy(&copied, stage.Bytes.GetDataOrNull() + staged.Data, sizeof(copied));
    CHECK(copied.Weight == 0.5F);
    CHECK(copied.Index == 3);
    CHECK(stage.ShouldResetSamples == true);
    uint32 version = 0;
    REQUIRE(stager.GetRangeVersion(TABLE, version) == Status::Ready);
    CHECK(version == 1);

    SECTION("a write computed from an older version is stale")
    {
        REQUIRE(stager.Begin(VIEW, 2) == Status::Ready);
        CHECK(stager.WriteRange(TABLE, 0, GetBytes(records.GetData(), 1), 0) == Status::Stale);
        CHECK(stager.Commit(stage) == Status::Stale);
    }
    SECTION("a borrowed read-only range cannot be mutated")
    {
        REQUIRE(stager.Begin(VIEW, 2) == Status::Ready);
        CHECK(stager.WriteRange(SNAPSHOT, 0, GetBytes(records.GetData(), 1), 0) == Status::Denied);
        CHECK(stager.Commit(stage) == Status::Denied);
    }
    SECTION("records stay within the declaration and Float32 fields stay finite")
    {
        REQUIRE(stager.Begin(VIEW, 2) == Status::Ready);
        CHECK(stager.WriteRange(TABLE, TABLE_RECORDS - 1, GetBytes(records.GetData(), 2), 1) == Status::InvalidValue);
        CHECK(stager.Commit(stage) == Status::InvalidValue);
        records[0].Weight = static_cast<float32>(0x1.fffffep127) * 2;
        REQUIRE(stager.Begin(VIEW, 3) == Status::Ready);
        CHECK(stager.WriteRange(TABLE, 0, GetBytes(records.GetData(), 1), 1) == Status::InvalidValue);
        CHECK(stager.Commit(stage) == Status::InvalidValue);
    }
    SECTION("one writer per range and version in a batch")
    {
        REQUIRE(stager.Begin(VIEW, 2) == Status::Ready);
        REQUIRE(stager.WriteRange(TABLE, 0, GetBytes(records.GetData(), 1), 1) == Status::Ready);
        CHECK(stager.WriteRange(TABLE, 1, GetBytes(records.GetData() + 1, 1), 1) == Status::Conflict);
        CHECK(stager.Commit(stage) == Status::Conflict);
    }
    REQUIRE(stager.GetRangeVersion(TABLE, version) == Status::Ready);
    CHECK(version == 1);
    CHECK(stager.GetReport().RejectedBatches >= 1);
}

TEST_CASE("A failed batch writes nothing and keeps the accepted state", "[render-scripts][staging]")
{
    Stager stager;
    const Plan plan;
    REQUIRE(stager.Compile(plan.Get(), GENERATION) == Status::Ready);
    Stage stage;
    StaticArray<Record, BATCH_BYTES / RECORD_BYTES + 1> records{};

    SECTION("an over-budget batch")
    {
        REQUIRE(stager.Begin(VIEW, 1) == Status::Ready);
        REQUIRE(stager.WriteInput(EXPOSURE, {HostType::Float32, 2}, 1) == Status::Ready);
        REQUIRE(stager.WriteRange(TABLE, 0, GetBytes(records.GetData(), 1), 0) == Status::Ready);
        CHECK(stager.WriteRange(SNAPSHOT, 0, GetBytes(records.GetData(), 1), 0) == Status::Denied);
        CHECK(stager.Commit(stage) == Status::Denied);
        REQUIRE(stager.Begin(VIEW, 2) == Status::Ready);
        CHECK(stager.WriteRange(TABLE, 0, GetBytes(records.GetData(), records.GetSize()), 0) == Status::Capacity);
        CHECK(stager.Commit(stage) == Status::Capacity);
    }
    SECTION("a missing branch")
    {
        REQUIRE(stager.Begin(VIEW, 1) == Status::Ready);
        REQUIRE(stager.WriteRange(TABLE, 0, GetBytes(records.GetData(), 1), 0) == Status::Ready);
        CHECK(stager.RequestBranch(SUM + 1) == Status::MissingBranch);
        CHECK(stager.Commit(stage) == Status::MissingBranch);
    }
    uint32 version = 0;
    REQUIRE(stager.GetRangeVersion(TABLE, version) == Status::Ready);
    CHECK(version == 0);
    REQUIRE(CommitEmpty(stager, VIEW, 3, stage) == Status::Ready);
    CHECK(Find(stage, EXPOSURE).Version == 0);
    CHECK(ToFloat(Find(stage, EXPOSURE).Bits) == static_cast<float32>(AUTHORED_EXPOSURE));
    CHECK(stage.Ranges.IsEmpty() == true);
    CHECK(stage.Bytes.IsEmpty() == true);
}

TEST_CASE("A frozen render rejects late writes", "[render-scripts][staging]")
{
    Stager stager;
    const Plan plan;
    REQUIRE(stager.Compile(plan.Get(), GENERATION) == Status::Ready);
    Stage stage;
    CHECK(stager.WriteInput(EXPOSURE, {HostType::Float32, 2}, 1) == Status::Closed);
    REQUIRE(CommitEmpty(stager, VIEW, 5, stage) == Status::Ready);
    CHECK(stager.Begin(VIEW, 5) == Status::Late);
    CHECK(stager.Begin(VIEW, 4) == Status::Stale);
    CHECK(stager.WriteInput(EXPOSURE, {HostType::Float32, 2}, 1) == Status::Closed);
    CHECK(stager.Commit(stage) == Status::Closed);
    REQUIRE(stager.Begin(VIEW, 6) == Status::Ready);
    CHECK(stager.Begin(OTHER_VIEW, 1) == Status::Closed);
    stager.Abort();
    REQUIRE(stager.Begin(OTHER_VIEW, 1) == Status::Ready);
    REQUIRE(stager.Commit(stage) == Status::Ready);
}

TEST_CASE("Feedback reaches only a later render of the same view", "[render-scripts][staging]")
{
    Stager stager;
    const Plan plan;
    REQUIRE(stager.Compile(plan.Get(), GENERATION) == Status::Ready);
    Stage stage;
    constexpr uint32 REQUESTED = 41;

    REQUIRE(CommitEmpty(stager, VIEW, REQUESTED - 1, stage) == Status::Ready);
    REQUIRE(stager.Begin(VIEW, REQUESTED) == Status::Ready);
    REQUIRE(stager.RequestBranch(PARTIALS) == Status::Ready);
    REQUIRE(stager.RequestBranch(SUM) == Status::Ready);
    REQUIRE(stager.Commit(stage) == Status::Ready);
    CHECK(stage.Branches.GetSize() == 2);
    // A diagnostic request keeps the samples.
    CHECK(stage.ShouldResetSamples == false);

    // Render 42 is submitted while the copy for 41 is pending, so it uses the initial value.
    REQUIRE(CommitEmpty(stager, VIEW, REQUESTED + 1, stage) == Status::Ready);
    CHECK(ToFloat(Find(stage, AUTO_EXPOSURE).Bits) == static_cast<float32>(AUTHORED_KEY));
    CHECK(Find(stage, AUTO_EXPOSURE).SourceRender == 0);

    // Renders that did not request the branch, unknown views and other views are ineligible.
    CHECK(stager.PublishFeedback(VIEW, REQUESTED - 1, LUMINANCE, {HostType::Float64, 1}) == Status::Stale);
    CHECK(stager.PublishFeedback(OTHER_VIEW, REQUESTED, LUMINANCE, {HostType::Float64, 1}) == Status::Stale);
    CHECK(stager.PublishFeedback(VIEW, REQUESTED, LUMINANCE + 1, {HostType::Float64, 1}) == Status::Denied);
    CHECK(stager.PublishFeedback(VIEW, REQUESTED, LUMINANCE, {HostType::Float32, 1}) == Status::InvalidValue);
    REQUIRE(stager.PublishFeedback(VIEW, REQUESTED, LUMINANCE, {HostType::Float64, 0.1}) == Status::Ready);
    // A duplicate or older result never replaces a newer one.
    CHECK(stager.PublishFeedback(VIEW, REQUESTED, LUMINANCE, {HostType::Float64, 2}) == Status::Stale);

    REQUIRE(CommitEmpty(stager, VIEW, REQUESTED + 2, stage) == Status::Ready);
    const StagedInput& delivered = Find(stage, AUTO_EXPOSURE);
    CHECK(ToFloat(delivered.Bits) == 0.1F);
    CHECK(delivered.SourceRender == REQUESTED);
    CHECK(delivered.ConversionError > 0);
    CHECK(delivered.IsChanged == true);
    // Prior values carry forward without another result.
    REQUIRE(CommitEmpty(stager, VIEW, REQUESTED + 3, stage) == Status::Ready);
    CHECK(ToFloat(Find(stage, AUTO_EXPOSURE).Bits) == 0.1F);
    CHECK(Find(stage, AUTO_EXPOSURE).IsChanged == false);
    CHECK(stager.GetReport().FeedbackAccepted == 1);
    // Two ineligible sources, one mistyped value and one duplicate; the unknown edge is denied, not counted.
    CHECK(stager.GetReport().FeedbackRejected == 4);
}

TEST_CASE("Resets restore initial values and retire outstanding results", "[render-scripts][staging]")
{
    Stager stager;
    const Plan plan;
    REQUIRE(stager.Compile(plan.Get(), GENERATION) == Status::Ready);
    Stage stage;
    REQUIRE(stager.Begin(VIEW, 1) == Status::Ready);
    REQUIRE(stager.RequestBranch(SUM) == Status::Ready);
    REQUIRE(stager.WriteInput(EXPOSURE, {HostType::Float32, 2}, 1) == Status::Ready);
    REQUIRE(stager.Commit(stage) == Status::Ready);
    REQUIRE(stager.PublishFeedback(VIEW, 1, LUMINANCE, {HostType::Float64, 2}) == Status::Ready);
    REQUIRE(CommitEmpty(stager, VIEW, 2, stage) == Status::Ready);
    REQUIRE(ToFloat(Find(stage, AUTO_EXPOSURE).Bits) == 2);

    SECTION("a sample reset restores a RestoreInitial edge")
    {
        REQUIRE(stager.Begin(VIEW, 3) == Status::Ready);
        REQUIRE(stager.WriteInput(SAMPLES, {HostType::UInt32, 4}, 1) == Status::Ready);
        REQUIRE(stager.Commit(stage) == Status::Ready);
        CHECK(stage.ShouldResetSamples == true);
        CHECK(ToFloat(Find(stage, AUTO_EXPOSURE).Bits) == static_cast<float32>(AUTHORED_KEY));
        CHECK(ToFloat(Find(stage, EXPOSURE).Bits) == 2);
    }
    SECTION("a view reset restores every input and rejects earlier results")
    {
        REQUIRE(stager.Begin(VIEW, 3) == Status::Ready);
        REQUIRE(stager.RequestBranch(SUM) == Status::Ready);
        REQUIRE(stager.Commit(stage) == Status::Ready);
        REQUIRE(stager.ResetView(VIEW) == Status::Ready);
        CHECK(stager.PublishFeedback(VIEW, 3, LUMINANCE, {HostType::Float64, 3}) == Status::Stale);
        REQUIRE(CommitEmpty(stager, VIEW, 4, stage) == Status::Ready);
        CHECK(ToFloat(Find(stage, EXPOSURE).Bits) == static_cast<float32>(AUTHORED_EXPOSURE));
        CHECK(Find(stage, EXPOSURE).Version == 0);
        CHECK(ToFloat(Find(stage, AUTO_EXPOSURE).Bits) == static_cast<float32>(AUTHORED_KEY));
        // Versions restart, so the host can write version one again.
        REQUIRE(stager.Begin(VIEW, 5) == Status::Ready);
        CHECK(stager.WriteInput(EXPOSURE, {HostType::Float32, 2}, 1) == Status::Ready);
        CHECK(stager.Commit(stage) == Status::Ready);
    }
}

TEST_CASE("Clean renders produce no staged work", "[render-scripts][staging]")
{
    Stager stager;
    const Plan plan;
    REQUIRE(stager.Compile(plan.Get(), GENERATION) == Status::Ready);
    Stage stage;
    constexpr uint32 RENDERS = 1000;
    for (uint32 render = 1; render <= RENDERS; ++render)
    {
        REQUIRE(CommitEmpty(stager, VIEW, render, stage) == Status::Ready);
        REQUIRE(stage.HasInputChanges == false);
        REQUIRE(stage.Ranges.IsEmpty() == true);
        REQUIRE(stage.Branches.IsEmpty() == true);
    }
    const StagingReport report = stager.GetReport();
    CHECK(report.CommittedRenders == RENDERS);
    CHECK(report.CleanRenders == RENDERS);
    CHECK(report.StagedBytes == 0);
}
