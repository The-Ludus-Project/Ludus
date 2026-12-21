#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/fixed_array.hpp>

/// Stage project render-script writes and optional GPU work at graph boundaries (RS4).
/// See "Resource access and ownership" in docs/architecture/render-graph-authoring.md for the
/// design and "Stage script writes and optional GPU work" in docs/development/render-graph-authoring.md
/// for the workflow and limits.
namespace ludus::runtime::render_script_staging
{
using namespace foundation;

/// Outcome of one staging operation. Every failure preserves the accepted state.
enum class Status : uint8
{
    Ready,          ///< Accepted.
    InvalidPlan,    ///< Repair the declaration that the plan names.
    InvalidValue,   ///< Supply a finite value of the declared host type, or declare a conversion.
    Denied,         ///< The declaration is read-only or not granted for this operation.
    Conflict,       ///< Two producers claim one input, range or branch result.
    Cycle,          ///< A branch reads its own or a later branch's result in the same render.
    MissingBranch,  ///< The requested or referenced GPU branch is not declared.
    MissingVersion, ///< Supply a nonzero source version with the value.
    Stale,          ///< Version, render or feedback source is not newer than the accepted one.
    Late,           ///< The render is already frozen. Stage the value for a later render.
    Capacity,       ///< Reduce staged bytes, views, retained renders or declarations.
    Closed,         ///< Begin a render before staging, or commit the open one first.
};

/// Shader-visible 32-bit word types, matching the RS1 Input and Buffer field layouts.
enum class ValueType : uint8
{
    Float32, ///< IEEE binary32.
    Int32,   ///< Two's complement signed word.
    UInt32,  ///< Unsigned word.
};

/// Type of the value the host or a completed result supplies.
enum class HostType : uint8
{
    Float64, ///< Host double precision. A Float32 port needs an explicit rounding conversion.
    Float32, ///< Already binary32.
    Int32,   ///< Signed integer.
    UInt32,  ///< Unsigned integer.
};

/// Explicit conversion from a host value to a shader-visible word.
enum class Conversion : uint8
{
    Exact,          ///< The value must be representable without rounding.
    RoundToNearest, ///< Float64 to Float32 only, rounding to nearest even. The error is reported.
};

/// Who produces an input's values. One producer per input.
enum class Producer : uint8
{
    Host,     ///< BeforeRender host writes.
    Feedback, ///< A completed branch result from an earlier render of the same view.
};

/// What survives a sample reset of a feedback-driven input.
enum class ResetPolicy : uint8
{
    KeepPrior,      ///< Keep the last accepted feedback value.
    RestoreInitial, ///< Return to the declared initial value.
};

/// One typed host value. Integers are carried exactly in Number.
struct HostValue
{
    HostType Type = HostType::Float64; ///< Supplied type, checked against the declaration.
    float64 Number = 0;                ///< Finite value; an integral value for integer types.
};

/// Maximum typed inputs per plan, matching one 128-byte input block.
inline constexpr usize MAX_INPUTS = 32;
/// Maximum declared upload ranges per plan.
inline constexpr usize MAX_RANGES = 32;
/// Maximum optional GPU branches per plan.
inline constexpr usize MAX_BRANCHES = 8;
/// Maximum feedback edges per plan.
inline constexpr usize MAX_FEEDBACK = 8;
/// Maximum resources one branch reads.
inline constexpr usize MAX_BRANCH_READS = 8;
/// Maximum Float32, Int32 or UInt32 fields per range record, as in RS1.
inline constexpr usize MAX_RECORD_FIELDS = 32;
/// Maximum views with independent input blocks and feedback.
inline constexpr usize MAX_VIEWS = 8;
/// Committed renders per view whose branch requests remain eligible for feedback.
inline constexpr usize RETAINED_RENDERS = 16;
/// Absolute ceiling of staged upload bytes in one render batch.
inline constexpr usize MAX_BATCH_BYTES = usize{64} * 1024;
/// Bytes of one shader-visible word.
inline constexpr usize WORD_BYTES = 4;

/// One typed graph input written before its consumer, such as a per-view exposure.
struct InputDeclaration
{
    uint32 Id = 0;                          ///< Nonzero stable ID, unique among inputs.
    ValueType Type = ValueType::Float32;    ///< Shader-visible word.
    HostType Source = HostType::Float32;    ///< Type every write must supply.
    Conversion Convert = Conversion::Exact; ///< Explicit conversion from Source to Type.
    float64 Initial = 0;                    ///< Typed authored default, used until a producer succeeds.
    Producer Writer = Producer::Host;       ///< The single producer of this input.
    bool ShouldResetSamples = false;        ///< True when a changed value invalidates accumulated samples.
};

/// One declared byte range of a persistent graph buffer, in whole records.
struct RangeDeclaration
{
    uint32 Id = 0;                        ///< Nonzero stable ID, unique among ranges.
    uint32 Resource = 0;                  ///< Persistent graph buffer that owns the bytes.
    usize ResourceBytes = 0;              ///< Allocation size of Resource; every range of it agrees.
    usize Offset = 0;                     ///< First byte, a multiple of the record stride.
    usize Count = 0;                      ///< Positive number of records.
    BorrowedView<const ValueType> Fields; ///< 1..MAX_RECORD_FIELDS words per record; copied by Compile.
    bool IsWritable = true;               ///< False for a borrowed read-only snapshot.
    bool ShouldResetSamples = false;      ///< True when a write invalidates accumulated samples.
};

/// One optional GPU branch, compiled ahead of time and dispatched only on request.
struct BranchDeclaration
{
    uint32 Id = 0;                    ///< Nonzero stable ID, unique among branches.
    BorrowedView<const uint32> Reads; ///< 1..MAX_BRANCH_READS graph resources; copied by Compile.
    uint32 Result = 0;                ///< Private resource the branch writes, read only after completion.
};

/// One feedback edge from a completed branch result to an input of a later render.
struct FeedbackDeclaration
{
    uint32 Id = 0;                              ///< Nonzero stable ID, unique among edges.
    uint32 Branch = 0;                          ///< Producing branch.
    uint32 Input = 0;                           ///< Feedback-produced input that receives the value.
    HostType Source = HostType::Float64;        ///< Type of the delivered result.
    ResetPolicy Reset = ResetPolicy::KeepPrior; ///< Behavior on a sample reset.
};

/// Complete plan of one graph instance and script generation. Borrowed for Compile only.
struct PlanDescription
{
    BorrowedView<const InputDeclaration> Inputs;      ///< At most MAX_INPUTS, in block order.
    BorrowedView<const RangeDeclaration> Ranges;      ///< At most MAX_RANGES.
    BorrowedView<const BranchDeclaration> Branches;   ///< At most MAX_BRANCHES, in dependency order.
    BorrowedView<const FeedbackDeclaration> Feedback; ///< At most MAX_FEEDBACK.
    usize MaximumBatchBytes = 0;                      ///< Positive upload budget per render, at most MAX_BATCH_BYTES.
};

/// Frozen value of one input for one render.
struct StagedInput
{
    uint32 Input = 0;                    ///< Declaration ID.
    ValueType Type = ValueType::Float32; ///< Shader-visible word type.
    uint32 Bits = 0;                     ///< Little-endian word as the consumer reads it.
    uint32 Version = 0;                  ///< Host source version, zero for the initial value.
    uint32 SourceRender = 0;             ///< Render whose result produced the value, zero otherwise.
    float64 ConversionError = 0;         ///< Absolute rounding error of the value, zero when exact.
    bool IsChanged = false;              ///< The word differs from this view's previous render.
};

/// One range written by this render. Unwritten ranges keep their previous version.
struct StagedRange
{
    uint32 Range = 0;    ///< Declaration ID.
    uint32 Resource = 0; ///< Destination persistent buffer.
    usize Offset = 0;    ///< Destination byte offset in Resource.
    usize Bytes = 0;     ///< Whole records, a multiple of WORD_BYTES.
    usize Data = 0;      ///< Byte offset of the payload in Stage::Bytes.
    uint32 Version = 0;  ///< New range version, one more than the version the write read.
};

/// Result of one committed render batch. Fixed storage; hold it in owned memory.
struct Stage
{
    uint32 Generation = 0;                      ///< Plan generation that produced the batch.
    uint32 View = 0;                            ///< Nonzero view ID.
    uint32 Render = 0;                          ///< Increasing per-view logical render serial.
    FixedArray<StagedInput, MAX_INPUTS> Inputs; ///< Every input in declaration order.
    FixedArray<StagedRange, MAX_RANGES> Ranges; ///< Only the ranges written for this render.
    FixedArray<uint32, MAX_BRANCHES> Branches;  ///< Requested branch IDs in declaration order.
    /// Range payloads. Valid until the next Begin, Compile or Reset of the stager. Copy before then.
    BorrowedView<const uint8> Bytes;
    bool HasInputChanges = false;    ///< Some input word differs from this view's previous render.
    bool ShouldResetSamples = false; ///< A sample-resetting input or range changed.
};

/// Per-render counters for budgets and zero-work checks.
struct StagingReport
{
    usize CommittedRenders = 0; ///< Successful commits since Compile.
    usize CleanRenders = 0;     ///< Commits with no input change, range write or branch request.
    usize RejectedBatches = 0;  ///< Batches discarded by a failed staging operation.
    usize StagedBytes = 0;      ///< Range payload bytes accepted since Compile.
    usize FeedbackAccepted = 0; ///< Results scheduled for a later render.
    usize FeedbackRejected = 0; ///< Stale, duplicate, out-of-order or ineligible results.
};

/// Opaque bounded state, allocated by Compile.
struct State;

/// Owner-thread staging for one graph instance. No device work, allocation after Compile, or waits.
/// Call Begin, stage writes and branch requests, then Commit once per scheduled view and render,
/// before encoding. A failed operation poisons the open batch: Commit then discards every write
/// and request of that render and keeps the previously accepted values, versions and feedback.
class Stager final
{
public:
    /// Construct without a plan. Every operation except Compile returns InvalidPlan.
    Stager() noexcept;
    /// Release the plan and staging storage.
    ~Stager() noexcept;
    /// One owner per graph instance.
    Stager(const Stager&) = delete;
    /// One owner per graph instance.
    Stager& operator=(const Stager&) = delete;

    /// Validate and copy a plan for a strictly increasing nonzero generation. Success starts every
    /// view at the declared initial values with version zero. Failure preserves the current plan.
    /// @return Ready, InvalidPlan, Conflict, Cycle, MissingBranch, Stale for an old generation or Capacity.
    [[nodiscard]] Status Compile(const PlanDescription& plan, uint32 generation) noexcept;
    /// Open the batch of one render. The render must exceed the view's last committed render;
    /// the same render is Late and an earlier one Stale. Applies feedback scheduled for this view.
    [[nodiscard]] Status Begin(uint32 view, uint32 render) noexcept;
    /// Stage one host value. Version must be nonzero and newer than the view's accepted version.
    [[nodiscard]] Status WriteInput(uint32 input, HostValue value, uint32 version) noexcept;
    /// Stage whole records of a writable range, copying the bytes before return.
    /// @param range Declared range ID; a read-only range is Denied.
    /// @param firstRecord Record index within the declaration.
    /// @param bytes Little-endian records; finite Float32 fields only.
    /// @param readVersion The range version the write was computed from. A mismatch is Stale,
    /// so a read/modify/write never overwrites a newer version. The write produces readVersion + 1.
    [[nodiscard]] Status
    WriteRange(uint32 range, usize firstRecord, BorrowedView<const uint8> bytes, uint32 readVersion) noexcept;
    /// Request one optional GPU branch for this render. Unrequested branches dispatch nothing.
    [[nodiscard]] Status RequestBranch(uint32 branch) noexcept;
    /// Publish the open batch atomically and close it. A poisoned batch returns its first failure.
    /// @param outStage Written only on Ready.
    [[nodiscard]] Status Commit(Stage& outStage) noexcept;
    /// Discard the open batch without counting a rejection.
    void Abort() noexcept;
    /// Schedule a completed branch result for this view's next render.
    /// @param view Nonzero view ID that rendered the result.
    /// @param feedback Declared feedback edge ID; an unknown edge is Denied.
    /// @param value Branch result, converted with the edge's host type and the input's conversion.
    /// @return Ready; InvalidPlan without a plan; Denied for an unknown edge; Stale for an unknown view or an
    /// ineligible, older or duplicate source; InvalidValue for a value that does not convert.
    /// @param sourceRender A committed render of this view that requested the edge's branch.
    /// It must be newer than the edge's previous source and still retained.
    [[nodiscard]] Status PublishFeedback(uint32 view, uint32 sourceRender, uint32 feedback, HostValue value) noexcept;
    /// Restart one view: initial values, version zero and no pending feedback.
    /// Results from renders before the reset become Stale.
    [[nodiscard]] Status ResetView(uint32 view) noexcept;
    /// Read the accepted version of a range, zero before its first write.
    [[nodiscard]] Status GetRangeVersion(uint32 range, uint32& outVersion) const noexcept;
    /// Copy counters since Compile; zero without a plan.
    [[nodiscard]] StagingReport GetReport() const noexcept;
    /// Release the plan and all state.
    void Reset() noexcept;

private:
    UniquePtr<State> mState;
    uint32 mLastGeneration = 0;
};

/// Convert one host value to its shader-visible word using the declared conversion.
/// @param value Host value; its Type must equal source.
/// @param source Declared host type.
/// @param type Shader-visible word type.
/// @param convert Exact, or RoundToNearest from Float64 to Float32 only.
/// @param outBits Written only on Ready.
/// @param outError Absolute rounding error, written only on Ready.
/// @return Ready, or InvalidValue for a mismatched host type, nonfinite or unrepresentable value.
[[nodiscard]] Status ConvertValue(HostValue value,
                                  HostType source,
                                  ValueType type,
                                  Conversion convert,
                                  uint32& outBits,
                                  float64& outError) noexcept;
} // namespace ludus::runtime::render_script_staging
