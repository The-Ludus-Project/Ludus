#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>

#include <ludus/foundation/containers/fixed_array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::runtime::render_scripts
{
using namespace foundation;

/// Host events in presentation order. Results can arrive on a later service turn.
enum class Phase : uint8
{
    Activated,            ///< Candidate initialization before publication.
    InputsChanged,        ///< Committed revision or one RV2 scheduled evaluation with its inputs.
    HostFrame,            ///< Shared presentation after simulation.
    BeforeRender,         ///< Prepare one logical execution.
    Submitted,            ///< Accepted enqueue, no CPU data.
    AccumulationComplete, ///< Final sample of an epoch.
    ResultsReady,         ///< Completed CPU summary.
    Retired,              ///< Final cleanup, including cancellation and replacement.
    Observe,              ///< Subscription only, every event without graph permissions.
};

/// Outcome of a synchronous owner-thread operation.
enum class Status : uint8
{
    Committed,    ///< Consume the whole batch once.
    Reused,       ///< Reuse frozen inputs for another band without replaying effects.
    Ignored,      ///< Disabled or duplicate event, no new commands.
    Stale,        ///< Identity expired or prerequisite event missing.
    InvalidPlan,  ///< Repair the provider or grant declaration.
    InvalidValue, ///< Supply a finite scalar of the declared type.
    Denied,       ///< Write only the declared input ordinal once.
    Capacity,     ///< Reduce views, outstanding requests or messages.
    Instructions, ///< Reduce work in the Luau callback.
    Memory,       ///< Reduce VM live storage or free host memory.
    Fault,        ///< Repair the failed script and apply a fresh generation.
    Busy,         ///< Defer nested dispatch until the current call returns.
    Previous,     ///< Delivered against captured inputs that are no longer live. State unchanged; label it Previous.
};

/// Typed values one completed request can deliver, matching renderer::MAX_READBACK_FIELDS.
inline constexpr usize MAX_RESULTS = 32;

/// One project activation. Use distinct hosts for live presentation and frozen captures.
struct Instance
{
    uint32 Session = 0;    ///< Running project session.
    uint32 Target = 0;     ///< Outermost World or direct scene activation.
    uint32 Graph = 0;      ///< Accepted graph and configuration instance.
    uint32 Generation = 0; ///< Strictly increasing script generation within this host.
    uint32 Capture = 0;    ///< Nonzero private run, zero for live presentation.
    /// Compare the complete activation key.
    bool operator==(const Instance&) const noexcept = default;
};

/// Scalar inputs passed with one evaluation.
inline constexpr usize MAX_EVENT_INPUTS = 16;

/// Value-only presentation snapshot, never a device or gameplay object.
struct Event
{
    Instance Owner{};                 ///< Copied unchanged through delayed completion.
    Phase Trigger = Phase::Activated; ///< Actual delivery phase.
    uint32 Revision = 0;              ///< Committed input serial.
    uint32 Frame = 0;                 ///< Shared presentation serial.
    float64 Delta = 0;                ///< Presentation seconds, clamped by the host.
    float64 SimulationDelta = 0;      ///< Zero when paused or capturing.
    uint32 View = 0;                  ///< Zero outside a view.
    uint32 Render = 0;                ///< Increasing per view, shared across bands.
    uint32 Sample = 0;                ///< Zero-based sample index.
    uint32 Epoch = 0;                 ///< Nonzero accumulation identity when applicable.
    uint32 Request = 0;               ///< Nonzero on submission with requested completion.
    float64 Result = 0;               ///< First of Results, or the only CPU scalar, at ResultsReady.
    float64 State = 0;                ///< Callback-local scalar, private to this view or shared host phase.
    /// ResultsReady only: up to MAX_RESULTS finite values in declared field order, borrowed for the dispatch.
    /// Empty delivers the Result scalar alone.
    BorrowedView<const float64> Results{nullptr, 0};
    /// Frozen scalar inputs of the evaluation in the operation's declared read order. Luau receives them
    /// as the one-based `event.Inputs` array. Activation takes them from Apply. InputsChanged, HostFrame,
    /// BeforeRender and ResultsReady take them from the dispatched event. Other phases deliver none.
    StaticArray<float64, MAX_EVENT_INPUTS> Inputs{};
    uint32 InputCount = 0; ///< Active prefix of Inputs, at most MAX_EVENT_INPUTS.
};

/// Scalar graph inputs supported by the host, plus numeric diagnostic messages.
enum class Kind : uint8
{
    Float32, ///< Rounded once to finite binary32.
    UInt32,  ///< Exact unsigned word.
    Message, ///< Diagnostic scalar without a graph destination.
};

/// One validated write or numeric message.
struct Command
{
    usize Attachment; ///< Zero-based saved invocation index.
    uint32 Port;      ///< One-based ordinal within the attachment, zero for messages.
    Kind Type;        ///< Admitted layout.
    float64 Value;    ///< Validated scalar.
    /// Compare command destination, type and value.
    bool operator==(const Command&) const noexcept = default;
};

/// Fixed storage bound for a single event across all attachments.
inline constexpr usize MAX_COMMANDS = 64;
/// Ordered, caller-owned result. Only Committed and Reused replace the output.
using Batch = FixedArray<Command, MAX_COMMANDS>;

/// Per-program VM limits and aggregate event budget.
struct Limits
{
    /// Default physical VM allowance per attachment, in bytes.
    static constexpr usize DEFAULT_HEAP_BYTES = usize{1024} * 1024;
    /// Default interpreter step allowance for one callback.
    static constexpr uint32 DEFAULT_INSTRUCTIONS = 10000;
    usize HeapBytes = DEFAULT_HEAP_BYTES;       ///< Physical VM heap including allocation headers.
    uint32 Instructions = DEFAULT_INSTRUCTIONS; ///< Interpreter steps per initialization or call.
    usize Messages = MAX_COMMANDS;              ///< Writes and diagnostic messages together.
};

/// Borrowed transactional writer. Never retain it beyond the callback.
/// Any rejected command poisons the whole batch even when the caller ignores the error.
class Commands final
{
public:
    /// The writer belongs to exactly one callback.
    Commands(const Commands&) = delete;
    /// The writer cannot be rebound to another batch.
    Commands& operator=(const Commands&) = delete;
    /// Stage a scalar using the one-based ordinal and exact declared type.
    Status Write(uint32 port, Kind type, float64 value) noexcept;
    /// Stage a bounded diagnostic value in invocation order.
    Status Report(float64 value) noexcept;
    /// Replace this callback's scalar at commit.
    Status SetState(float64 value) noexcept;

private:
    friend struct Generation;
    Commands(Batch& inoutBatch,
             BorrowedView<const Kind> ports,
             usize attachment,
             Limits limits,
             float64 state) noexcept;
    Batch& mBatch;
    BorrowedView<const Kind> mPorts;
    usize mAttachment;
    usize mLimit;
    float64 mState;
    Status mStatus = Status::Committed;
};

/// Statically registered trusted adapter. Stage effects only through the borrowed writer.
/// Native code must bound its own work and return Committed on success.
using Callback = Status (*)(const Event&, Commands&) noexcept;

/// One entry in resolved order. Supply exactly one provider. Apply borrows inputs only during the call.
struct Program
{
    Phase Trigger = Phase::Observe; ///< One resolved cadence or an unprivileged host observer.
    /// Ordered scalar layouts: RS1 graph inputs, then the operation's variables. Submitted,
    /// AccumulationComplete, Retired and Observe programs write none.
    BorrowedView<const Kind> Ports;
    Callback NativeOrNull = nullptr;    ///< Trusted static function, no dynamic loading.
    BorrowedView<const uint8> Bytecode; ///< Only trusted paired compiler output, never arbitrary files.
};

/// Opaque storage owned only by Host.
struct Generation;

/// Built with the Behavior provider or LUDUS_BUILD_RENDER_SCRIPTS. Not part of the installed SDK.
/// Single-owner presentation loop. No timers, encoding, simulation or device waits.
class Host final
{
public:
    /// Starts disabled, with no VM or allocated generation.
    Host() noexcept;
    /// Release any remaining generation. Use Retire for explicit final delivery.
    ~Host() noexcept;
    /// Each host exclusively owns its interpreter state.
    Host(const Host&) = delete;
    /// Use Apply to replace the live generation.
    Host& operator=(const Host&) = delete;

    /// Load and activate in isolation. Failed candidates leave the current generation live.
    /// @param owner Activation key. Its Generation is newer than every earlier one, else the call is Stale.
    /// @param programs One program per operation, copied before the call returns.
    /// @param limits Budgets of the generation.
    /// @param outBatch Output of the Activated programs. Written only on success.
    /// @param inputs At most MAX_EVENT_INPUTS finite values for the Activated programs, borrowed for the call.
    [[nodiscard]] Status Apply(Instance owner,
                               BorrowedView<const Program> programs,
                               Limits limits,
                               Batch& outBatch,
                               BorrowedView<const float64> inputs = {nullptr, 0}) noexcept;
    /// Deliver inputs, presentation, render or completion. The host freezes time and revision
    /// at preparation. Later events name that render by owner, view, frame and render serial.
    /// ResultsReady releases the request once its identity matches, whatever the outcome. It carries the
    /// captured revision, frame and render, even when a later render of the view was already prepared.
    /// A live result whose captured revision is older than the committed one returns Previous with its
    /// messages and no state change. A capture freezes its revision and never reports Previous.
    /// An InputsChanged event needs a strictly increasing Revision, such as an RV2 run identity,
    /// and finite Inputs; its programs may write their declared outputs.
    [[nodiscard]] Status Dispatch(const Event& event, Batch& outBatch) noexcept;
    /// Release an outstanding request whose copy failed, was cancelled or can never complete, so the view
    /// can request again. Name it as Submitted did, by owner, view, frame, render and request serial.
    /// @return Committed when released; Stale for an unknown, delivered or already released request; Busy nested.
    [[nodiscard]] Status Cancel(const Event& request) noexcept;
    /// Cancel pending work and release storage even if the final handler fails.
    [[nodiscard]] Status Retire(Instance owner, Batch& outBatch) noexcept;
    /// Live VM allocation bytes, zero when disabled or native-only.
    [[nodiscard]] usize GetLiveBytes() const noexcept;

private:
    UniquePtr<Generation> mLive;
    uint32 mLastGeneration = 0;
    bool mIsBusy = false;
};
} // namespace ludus::runtime::render_scripts
