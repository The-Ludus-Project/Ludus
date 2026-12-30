#include <ludus/runtime/world_data/session.hpp>

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include "internal/declaration.hpp"
#include "internal/extraction.hpp"

#include <new>

namespace ludus::runtime::world_data
{
namespace
{
using foundation::StaticArray;
using internal::Declaration;
using variables::Progress;

// Each declaration is one InputsChanged operation with a source channel and a records channel.
constexpr usize CHANNELS_PER_DECLARATION = 2;
constexpr usize PLAN_CHANNELS = MAX_DECLARATIONS * CHANNELS_PER_DECLARATION;
static_assert(MAX_DECLARATIONS <= variables::MAX_OPERATIONS && PLAN_CHANNELS <= variables::MAX_CHANNELS);

[[nodiscard]] constexpr uint32 GetSourceChannel(usize declaration) noexcept
{
    return static_cast<uint32>(declaration * CHANNELS_PER_DECLARATION);
}

/// Self-contained packing input, so later World edits, a replaced mapping or a new activation cannot reach it.
class PackingJob final : public WorldDataJob
{
public:
    enum class Phase : uint8
    {
        Free,
        Running,
        /// Dropped by the schedule. The worker may still use it.
        Abandoned,
    };

    void Execute() noexcept override
    {
        Result = Plan.Pack(LayoutKey, RowCount, Values, Bytes);
    }

    Phase State = Phase::Free;
    variables::Ticket Ticket;
    render_script_staging::WorldRecordPlan Plan;
    render_script_staging::WorldRecordKey LayoutKey;
    usize RowCount = 0;
    foundation::Array<render_script_staging::HostValue> Values;
    foundation::Array<uint8> Bytes;
    render_script_staging::WorldRecordResult Result;
};

struct DependencyTables final
{
    StaticArray<variables::Operation, MAX_DECLARATIONS> Operations{};
    StaticArray<uint32, PLAN_CHANNELS> References{};
    StaticArray<uint32, PLAN_CHANNELS + 1> DependentStart{};
    StaticArray<uint32, MAX_DECLARATIONS> Dependents{};

    [[nodiscard]] variables::Plan MakePlan(usize count) noexcept
    {
        for (usize i = 0; i < count; ++i)
        {
            const uint32 source = GetSourceChannel(i);
            const uint32 declaration = static_cast<uint32>(i);
            Operations[i] =
            {
                .When = variables::Trigger::InputsChanged,
                .FirstInput = source,
                .InputCount = 1,
                .FirstOutput = source + 1,
                .OutputCount = 1,
            };
            References[source] = source;
            References[source + 1] = source + 1;
            DependentStart[source] = declaration;
            DependentStart[source + 1] = declaration + 1;
            Dependents[i] = declaration;
        }
        const usize channels = count * CHANNELS_PER_DECLARATION;
        DependentStart[channels] = static_cast<uint32>(count);
        return
        {
            .Operations = {Operations.GetData(), count},
            .References = {References.GetData(), channels},
            .DependentStart = {DependentStart.GetData(), channels + 1},
            .Dependents = {Dependents.GetData(), count},
            .ChannelCount = static_cast<uint32>(channels),
        };
    }
};
} // namespace

struct WorldDataSession::State final : variables::Evaluator
{
    variables::Schedule Schedule;
    DependencyTables Tables;
    foundation::Array<Declaration> Declarations;
    StaticArray<PackingJob, variables::MAX_JOBS> Jobs{};
    WorldDataSource* SourceOrNull = nullptr;
    WorldDataJobRunner* RunnerOrNull = nullptr;
    WorldDataCounters Counters;
    foundation::Array<uint8> Snapshot;
    foundation::Array<uint8> Outputs;
    uint64 Activation = 0;
    uint64 Revision = 0;
    /// Whether Present is reading the source.
    bool IsPresenting = false;

    [[nodiscard]] Progress Check() const noexcept
    {
        if (IsPresenting == true)
        {
            return Progress::Busy;
        }
        return Declarations.IsEmpty() == true ? Progress::Inactive : Progress::Ready;
    }

    [[nodiscard]] Progress GetProgress(uint64 revision) const noexcept
    {
        Progress result = Progress::Ready;
        for (const Declaration& declaration : Declarations)
        {
            if (declaration.Represents(revision, Revision) == true)
            {
                continue;
            }
            if (declaration.IsRunning == false && declaration.Error.Status != WorldDataStatus::Ready)
            {
                return Progress::Blocked;
            }
            result = Progress::Pending;
        }
        return result;
    }

    [[nodiscard]] PackingJob* FindJobOrNull(variables::Ticket ticket) noexcept
    {
        for (PackingJob& job : Jobs)
        {
            if (job.State == PackingJob::Phase::Running && job.Ticket.Run == ticket.Run)
            {
                return &job;
            }
        }
        return nullptr;
    }

    [[nodiscard]] bool TryStartJob(Declaration& inoutDeclaration, variables::Ticket ticket) noexcept
    {
        const internal::Definition& definition = inoutDeclaration.GetDefinition();
        if (RunnerOrNull == nullptr || definition.DeferredRows == 0 ||
            inoutDeclaration.Work.Rows.GetSize() < definition.DeferredRows)
        {
            return false;
        }
        for (PackingJob& job : Jobs)
        {
            if (job.State != PackingJob::Phase::Free)
            {
                continue;
            }
            job.State = PackingJob::Phase::Running;
            job.Ticket = ticket;
            job.Plan = definition.Plan;
            job.LayoutKey = definition.LayoutKey;
            job.RowCount = inoutDeclaration.Work.Rows.GetSize();
            job.Values.Swap(inoutDeclaration.Work.Values);
            job.Bytes.Swap(inoutDeclaration.Work.Staged);
            job.Result = { .Code = render_script_staging::Status::Stale, .Repair = "Retry the dropped packing job" };
            if (RunnerOrNull->Start(job) == true)
            {
                ++Counters.Jobs;
                return true;
            }
            ReturnStorage(inoutDeclaration, job);
            job.State = PackingJob::Phase::Free;
            return false;
        }
        return false;
    }

    static void ReturnStorage(Declaration& inoutDeclaration, PackingJob& inoutJob) noexcept
    {
        inoutDeclaration.Work.Values.Swap(inoutJob.Values);
        inoutDeclaration.Work.Staged.Swap(inoutJob.Bytes);
    }

    [[nodiscard]] variables::Ticket FindProducer(uint64 run) const noexcept
    {
        for (usize i = 0; run != 0 && i < Declarations.GetSize(); ++i)
        {
            if (Declarations[i].ProducerRun == run)
            {
                return {static_cast<uint32>(i), run};
            }
        }
        return {};
    }

    [[nodiscard]] WorldDataStatus StartProducer(Declaration& inoutDeclaration,
                                                const variables::Invocation& invocation) noexcept
    {
        const WorldDataStatus status = inoutDeclaration.EncodeSnapshot(Snapshot);
        if (status != WorldDataStatus::Ready)
        {
            return status;
        }
        const usize bytes = inoutDeclaration.GetDefinition().Producer.OutputBytes;
        if (Outputs.TryResize(bytes) == false)
        {
            return internal::Fail(inoutDeclaration.Error,
                                  WorldDataStatus::OutOfMemory,
                                  "Free memory and retry project extraction");
        }
        const render_callbacks::Request request
        {
            .Context = { .Why = invocation.Why, .Run = invocation.Run },
            .Inputs = Snapshot,
            .OutputBytes = static_cast<uint32>(bytes),
        };
        render_callbacks::Status result;
        LUDUS_REQUIRE(inoutDeclaration.ExecutorOrNull != nullptr);
        if (inoutDeclaration.ExecutorOrNull->Start(request, Outputs, result) == true)
        {
            return inoutDeclaration.FinishProducer(result, Outputs);
        }
        inoutDeclaration.IsRunning = true;
        inoutDeclaration.ProducerRun = invocation.Run;
        return WorldDataStatus::Ready;
    }

    [[nodiscard]] variables::Outcome Evaluate(const variables::Invocation& invocation) noexcept override
    {
        if (IsPresenting == false || SourceOrNull == nullptr)
        {
            return variables::Outcome::Busy;
        }
        Declaration& declaration = Declarations[invocation.Operation];
        if (declaration.ExecutorOrNull != nullptr && invocation.CanDefer == false)
        {
            return variables::Outcome::Busy;
        }
        declaration.Pending.IsAnnounced = true;
        declaration.Pending.ShouldRun = false;
        const variables::Ticket ticket{ .Operation = invocation.Operation, .Run = invocation.Run };
        WorldDataStatus status = declaration.Gather(*SourceOrNull, Revision, Counters);
        if (status == WorldDataStatus::Ready && declaration.ExecutorOrNull != nullptr)
        {
            status = StartProducer(declaration, invocation);
            if (declaration.IsRunning == true)
            {
                ++Counters.Jobs;
                return variables::Outcome::Deferred;
            }
            if (status == WorldDataStatus::Ready)
            {
                Counters.PackedBytes += declaration.Work.Staged.GetSize();
            }
        }
        else if (status == WorldDataStatus::Ready)
        {
            Counters.PackedBytes += declaration.Work.Staged.GetSize();
            if (invocation.CanDefer == true && TryStartJob(declaration, ticket) == true)
            {
                declaration.IsRunning = true;
                return variables::Outcome::Deferred;
            }
            status = declaration.Pack();
        }
        if (status != WorldDataStatus::Ready)
        {
            declaration.Error.Declaration = invocation.Operation;
            declaration.Restore();
            ++Counters.Failures;
            return variables::Outcome::Failed;
        }
        return variables::Outcome::Staged;
    }

    [[nodiscard]] bool Publish(variables::Ticket ticket, uint64& outChanged) noexcept override
    {
        Declaration& declaration = Declarations[ticket.Operation];
        declaration.IsRunning = false;
        outChanged = declaration.Publish(Counters) == true ? 1 : 0;
        return true;
    }

    void Discard(variables::Ticket ticket) noexcept override
    {
        PackingJob* jobOrNull = FindJobOrNull(ticket);
        if (jobOrNull != nullptr)
        {
            jobOrNull->State = PackingJob::Phase::Abandoned;
        }
        Declaration& declaration = Declarations[ticket.Operation];
        if (declaration.ProducerRun != 0)
        {
            LUDUS_REQUIRE(declaration.ExecutorOrNull != nullptr);
            declaration.ProducerRun = 0;
            declaration.ExecutorOrNull->Stop(ticket.Run);
        }
        declaration.Restore();
        declaration.IsRunning = false;
        ++Counters.Failures;
    }

    /// Tell the schedule about new work. A declaration with a running job finishes its frozen inputs first,
    /// so sustained motion cannot starve it.
    void Announce() noexcept
    {
        for (usize i = 0; i < Declarations.GetSize(); ++i)
        {
            internal::PendingWork& pending = Declarations[i].Pending;
            if (Declarations[i].IsRunning == true)
            {
                continue;
            }
            if (pending.ShouldRun == true)
            {
                LUDUS_REQUIRE(Schedule.Refresh(static_cast<uint32>(i)) == Progress::Ready);
            }
            else if (pending.Since != 0 && pending.IsAnnounced == false)
            {
                const uint32 channel = GetSourceChannel(i);
                LUDUS_REQUIRE(Schedule.Change({&channel, 1}) == Progress::Ready);
            }
        }
    }
};

bool WorldDataRecords::FindRow(std::string_view key, usize& outRow) const noexcept
{
    const usize row = internal::FindMember(Members, key);
    if (IsExpanded == true || row == Members.GetSize())
    {
        return false;
    }
    outRow = row;
    return true;
}

bool WorldDataRecords::FindRows(std::string_view key, WorldDataRange& outRows) const noexcept
{
    const usize member = internal::FindMember(Members, key);
    if (member == Members.GetSize())
    {
        return false;
    }
    if (IsExpanded == false)
    {
        outRows = { .First = member, .Count = 1 };
        return true;
    }
    usize first = 0;
    usize last = Elements.GetSize();
    while (first < last)
    {
        const usize middle = first + (last - first) / 2;
        if (Elements[middle].Member < member)
        {
            first = middle + 1;
        }
        else
        {
            last = middle;
        }
    }
    last = first;
    while (last < Elements.GetSize() && Elements[last].Member == member)
    {
        ++last;
    }
    outRows = { .First = first, .Count = last - first };
    return true;
}

bool WorldDataRecords::FindElement(const WorldElementId& element, usize& outRow) const noexcept
{
    WorldDataRange rows;
    if (IsExpanded == false || FindRows(element.Entity, rows) == false)
    {
        return false;
    }
    for (usize row = rows.First; row < rows.First + rows.Count; ++row)
    {
        if (Elements[row].Key == element.Key)
        {
            outRow = row;
            return true;
        }
    }
    return false;
}

bool WorldDataCapture::TryCopy(const WorldDataRecords& records) noexcept
{
    foundation::Array<uint8> bytes;
    foundation::Array<content::identity_records::WorldQueryMember> members;
    foundation::Array<WorldDataRange> changedRows;
    foundation::Array<content::ResourceId> removed;
    foundation::Array<WorldElementRow> elements;
    foundation::Array<WorldRemovedElement> removedElements;
    if (bytes.TryAddRange(records.Bytes) == false || members.TryAddRange(records.Members) == false ||
        changedRows.TryAddRange(records.ChangedRows) == false || removed.TryAddRange(records.Removed) == false ||
        elements.TryAddRange(records.Elements) == false ||
        removedElements.TryAddRange(records.RemovedElements) == false)
    {
        return false;
    }
    mRecords = records;
    mBytes.Swap(bytes);
    mMembers.Swap(members);
    mChangedRows.Swap(changedRows);
    mRemoved.Swap(removed);
    mElements.Swap(elements);
    mRemovedElements.Swap(removedElements);
    mRecords.Bytes = {};
    mRecords.Members = {};
    mRecords.ChangedRows = {};
    mRecords.Removed = {};
    mRecords.Elements = {};
    mRecords.RemovedElements = {};
    return true;
}

WorldDataRecords WorldDataCapture::GetRecords() const noexcept
{
    WorldDataRecords records = mRecords;
    records.Bytes = mBytes;
    records.Members = mMembers;
    records.ChangedRows = mChangedRows;
    records.Removed = mRemoved;
    records.Elements = mElements;
    records.RemovedElements = mRemovedElements;
    return records;
}

WorldDataSession::WorldDataSession() noexcept = default;

WorldDataSession::~WorldDataSession() noexcept
{
    if (mState.Get() != nullptr)
    {
        mState->Schedule.Retire();
    }
    LUDUS_REQUIRE(HasJobs() == false, "Report every accepted World Data job before destroying its session.");
}

WorldDataStatus WorldDataSession::Activate(BorrowedView<const WorldDataDeclaration> declarations,
                                           WorldDataSource& inoutSource,
                                           WorldDataJobRunner* inoutRunnerOrNull,
                                           WorldDataError& outError) noexcept
{
    const usize count = declarations.GetSize();
    if (declarations.IsValid() == false || count == 0 || count > MAX_DECLARATIONS ||
        (mState.Get() != nullptr && mState->IsPresenting == true))
    {
        outError = {};
        return internal::Fail(outError,
                              WorldDataStatus::InvalidPlan,
                              "Declare 1 to 16 World Data arrays outside a source or runner callback");
    }
    foundation::Array<Declaration> compiled;
    if (mState.Get() == nullptr)
    {
        mState.Reset(new (std::nothrow) State);
    }
    if (mState.Get() == nullptr || compiled.TryResize(count) == false)
    {
        outError = {};
        return internal::Fail(outError, WorldDataStatus::OutOfMemory, "Free memory and activate World Data again");
    }
    constexpr uint64 FIRST_REVISION = 1;
    for (usize i = 0; i < count; ++i)
    {
        outError = { .Declaration = i };
        for (usize j = 0; j < i; ++j)
        {
            if (declarations[i].ExecutorOrNull != nullptr &&
                declarations[i].ExecutorOrNull == declarations[j].ExecutorOrNull)
            {
                return internal::Fail(outError,
                                      WorldDataStatus::InvalidPlan,
                                      "Give each project producer its own executor");
            }
        }
        const WorldDataStatus status = compiled[i].Compile(declarations[i], FIRST_REVISION, outError);
        if (status != WorldDataStatus::Ready)
        {
            return status;
        }
    }
    State& state = *mState;
    // Retire first. It returns running jobs to the declarations that started them.
    state.Schedule.Retire();
    state.Declarations.Swap(compiled);
    state.SourceOrNull = &inoutSource;
    state.RunnerOrNull = inoutRunnerOrNull;
    state.Counters = {};
    state.Revision = FIRST_REVISION;
    ++state.Activation;
    LUDUS_REQUIRE(state.Schedule.Activate(state.Tables.MakePlan(count), state) == Progress::Ready);
    outError = {};
    return WorldDataStatus::Ready;
}

WorldDataStatus
WorldDataSession::Replace(usize declaration, const WorldDataDeclaration& replacement, WorldDataError& outError) noexcept
{
    outError = { .Declaration = declaration };
    if (mState.Get() == nullptr || mState->Check() != Progress::Ready || declaration >= mState->Declarations.GetSize())
    {
        return internal::Fail(outError, WorldDataStatus::InvalidPlan, "Replace an active World Data declaration");
    }
    for (usize i = 0; i < mState->Declarations.GetSize(); ++i)
    {
        if (i != declaration && replacement.ExecutorOrNull != nullptr &&
            replacement.ExecutorOrNull == mState->Declarations[i].ExecutorOrNull)
        {
            return internal::Fail(outError,
                                  WorldDataStatus::InvalidPlan,
                                  "Give each project producer its own executor");
        }
    }
    internal::Definition definition;
    const WorldDataStatus status = internal::CompileDefinition(replacement, definition, outError);
    if (status != WorldDataStatus::Ready)
    {
        return status;
    }
    State& state = *mState;
    Declaration& target = state.Declarations[declaration];
    if (target.IsRunning == true)
    {
        LUDUS_REQUIRE(state.Schedule.Cancel(static_cast<uint32>(declaration)) == Progress::Ready);
    }
    target.ExecutorOrNull = replacement.ExecutorOrNull;
    target.SetDefinition(foundation::Move(definition), ++state.Revision);
    target.Error = {};
    outError = {};
    return WorldDataStatus::Ready;
}

Progress WorldDataSession::Commit(BorrowedView<const WorldChange> changes) noexcept
{
    const Progress status = mState.Get() == nullptr ? Progress::Inactive : mState->Check();
    if (status != Progress::Ready || changes.IsValid() == false)
    {
        return status != Progress::Ready ? status : Progress::Denied;
    }
    State& state = *mState;
    ++state.Revision;
    for (const WorldChange& change : changes)
    {
        for (Declaration& declaration : state.Declarations)
        {
            state.Counters.FineChanges += declaration.Mark(change, state.Revision) == true ? 1 : 0;
        }
    }
    return Progress::Ready;
}

Progress WorldDataSession::Invalidate() noexcept
{
    const Progress status = mState.Get() == nullptr ? Progress::Inactive : mState->Check();
    if (status != Progress::Ready)
    {
        return status;
    }
    ++mState->Revision;
    for (Declaration& declaration : mState->Declarations)
    {
        declaration.MarkFull(mState->Revision);
        ++mState->Counters.BroadInvalidations;
    }
    return Progress::Ready;
}

Progress WorldDataSession::Refresh(usize declaration) noexcept
{
    const Progress status = mState.Get() == nullptr ? Progress::Inactive : mState->Check();
    if (status != Progress::Ready || declaration >= mState->Declarations.GetSize())
    {
        return status != Progress::Ready ? status : Progress::Denied;
    }
    mState->Declarations[declaration].MarkFull(++mState->Revision);
    return Progress::Ready;
}

Progress WorldDataSession::Retry(usize declaration) noexcept
{
    const Progress status = mState.Get() == nullptr ? Progress::Inactive : mState->Check();
    if (status != Progress::Ready || declaration >= mState->Declarations.GetSize())
    {
        return status != Progress::Ready ? status : Progress::Denied;
    }
    Declaration& target = mState->Declarations[declaration];
    target.Pending.ShouldRun = target.Error.Status != WorldDataStatus::Ready;
    return Progress::Ready;
}

Progress WorldDataSession::Present(uint64 frame) noexcept
{
    const Progress status = mState.Get() == nullptr ? Progress::Inactive : mState->Check();
    if (status != Progress::Ready)
    {
        return status;
    }
    State& state = *mState;
    state.Announce();
    state.IsPresenting = true;
    const Progress presented = state.Schedule.Present(frame);
    state.IsPresenting = false;
    return presented != Progress::Ready ? presented : state.GetProgress(state.Revision);
}

Progress WorldDataSession::Prepare(const WorldDataRender& render) noexcept
{
    const Progress status = mState.Get() == nullptr ? Progress::Inactive : mState->Check();
    if (status != Progress::Ready)
    {
        return status;
    }
    const Progress progress = mState->GetProgress(render.Revision);
    return progress != Progress::Ready ? progress : mState->Schedule.Prepare(render.View, render.Render);
}

Progress WorldDataSession::CloseView(uint64 view) noexcept
{
    return mState.Get() == nullptr ? Progress::Stale : mState->Schedule.CloseView(view);
}

Progress WorldDataSession::Complete(WorldDataJob& inoutJob) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Progress::Stale;
    }
    State& state = *mState;
    for (PackingJob& job : state.Jobs)
    {
        if (&job != &inoutJob)
        {
            continue;
        }
        const PackingJob::Phase phase = job.State;
        if (phase == PackingJob::Phase::Running && state.IsPresenting == true)
        {
            return Progress::Busy;
        }
        job.State = PackingJob::Phase::Free;
        if (phase != PackingJob::Phase::Running)
        {
            return Progress::Stale;
        }
        Declaration& declaration = state.Declarations[job.Ticket.Operation];
        State::ReturnStorage(declaration, job);
        const bool isPacked = job.Result.Code == render_script_staging::Status::Ready;
        if (isPacked == false)
        {
            (void)declaration.FailPack(job.Result);
            declaration.Error.Declaration = job.Ticket.Operation;
        }
        return state.Schedule.Complete(job.Ticket, isPacked);
    }
    return Progress::Stale;
}

Progress WorldDataSession::CompleteProducer(uint64 run,
                                            const render_callbacks::Status& status,
                                            BorrowedView<const uint8> outputs) noexcept
{
    if (mState.Get() == nullptr || mState->Check() != Progress::Ready)
    {
        return mState.Get() == nullptr ? Progress::Stale : mState->Check();
    }
    State& state = *mState;
    const variables::Ticket ticket = state.FindProducer(run);
    if (ticket.Run == 0)
    {
        return Progress::Stale;
    }
    Declaration& declaration = state.Declarations[ticket.Operation];
    declaration.ProducerRun = 0;
    const bool isReady = declaration.FinishProducer(status, outputs) == WorldDataStatus::Ready;
    if (isReady == true)
    {
        state.Counters.PackedBytes += declaration.Work.Staged.GetSize();
    }
    else
    {
        declaration.Error.Declaration = ticket.Operation;
    }
    return state.Schedule.Complete(ticket, isReady);
}

Progress WorldDataSession::CancelProducer(usize declaration) noexcept
{
    if (mState.Get() == nullptr || mState->Check() != Progress::Ready)
    {
        return mState.Get() == nullptr ? Progress::Stale : mState->Check();
    }
    if (declaration >= mState->Declarations.GetSize() || mState->Declarations[declaration].ProducerRun == 0)
    {
        return Progress::Stale;
    }
    const Progress status = mState->Schedule.Cancel(static_cast<uint32>(declaration));
    if (status == Progress::Ready)
    {
        mState->Declarations[declaration].Pending.ShouldRun = true;
    }
    return status;
}

uint64 WorldDataSession::GetRevision() const noexcept
{
    return mState.Get() == nullptr ? 0 : mState->Revision;
}

WorldDataRecords WorldDataSession::GetRecords(usize declaration) const noexcept
{
    if (mState.Get() == nullptr || declaration >= mState->Declarations.GetSize())
    {
        return {};
    }
    WorldDataRecords records = mState->Declarations[declaration].GetRecords(mState->Revision);
    records.Activation = mState->Activation;
    return records;
}

bool WorldDataSession::TryGetElementPose(usize declaration,
                                         const WorldElementSourceVersion& source,
                                         foundation::math::Affine3& outEntityToWorld) const noexcept
{
    if (mState.Get() == nullptr || declaration >= mState->Declarations.GetSize())
    {
        return false;
    }
    const Declaration& current = mState->Declarations[declaration];
    return current.Represents(mState->Revision, mState->Revision) == true &&
           current.TryGetElementPose(source, outEntityToWorld) == true;
}

WorldDataError WorldDataSession::GetError(usize declaration) const noexcept
{
    return mState.Get() == nullptr || declaration >= mState->Declarations.GetSize()
               ? WorldDataError{}
               : mState->Declarations[declaration].Error;
}

WorldDataCounters WorldDataSession::GetCounters() const noexcept
{
    return mState.Get() == nullptr ? WorldDataCounters{} : mState->Counters;
}

bool WorldDataSession::HasJobs() const noexcept
{
    if (mState.Get() == nullptr)
    {
        return false;
    }
    for (const PackingJob& job : mState->Jobs)
    {
        if (job.State != PackingJob::Phase::Free)
        {
            return true;
        }
    }
    return false;
}
} // namespace ludus::runtime::world_data
