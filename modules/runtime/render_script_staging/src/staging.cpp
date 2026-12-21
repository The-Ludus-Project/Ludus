#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/runtime/render_script_staging/staging.hpp>

#include <cstring>
#include <new>

namespace ludus::runtime::render_script_staging
{
namespace
{
constexpr float64 MAX_BINARY32 = 0x1.fffffep127;
constexpr float64 MIN_INT32 = -2147483648.0;
constexpr float64 MAX_INT32 = 2147483647.0;
constexpr float64 MAX_UINT32 = 4294967295.0;
constexpr usize ABSENT = ~usize{0};

struct Input
{
    InputDeclaration Declaration{};
    uint32 InitialBits = 0;
    usize Edge = ABSENT;
};

struct Range
{
    RangeDeclaration Declaration{};
    FixedArray<ValueType, MAX_RECORD_FIELDS> Fields;
    usize Stride = 0;
    uint32 Version = 0;
};

struct Branch
{
    uint32 Id = 0;
    FixedArray<uint32, MAX_BRANCH_READS> Reads;
    uint32 Result = 0;
};

struct Edge
{
    FeedbackDeclaration Declaration{};
    usize Input = 0;
    usize Branch = 0;
};

struct Value
{
    uint32 Bits = 0;
    uint32 Version = 0;
    uint32 SourceRender = 0;
    float64 Error = 0;
};

struct Pending
{
    bool HasValue = false;
    uint32 LastSource = 0;
    Value Delivered{};
};

struct Retained
{
    uint32 Render = 0;
    uint32 BranchMask = 0;
};

struct View
{
    uint32 Id = 0;
    uint32 LastRender = 0;
    StaticArray<Value, MAX_INPUTS> Values{};
    StaticArray<Pending, MAX_FEEDBACK> Feedback{};
    StaticArray<Retained, RETAINED_RENDERS> History{};
    usize NextHistory = 0;
};

struct Write
{
    bool HasValue = false;
    Value Staged{};
};

struct Batch
{
    bool IsOpen = false;
    bool IsPoisoned = false;
    Status Failure = Status::Ready;
    usize View = 0;
    uint32 Render = 0;
    StaticArray<Write, MAX_INPUTS> Inputs{};
    FixedArray<StagedRange, MAX_RANGES> Ranges;
    uint32 BranchMask = 0;
    usize Bytes = 0;
};

bool IsIntegral(float64 value) noexcept
{
    return static_cast<float64>(static_cast<int64>(value)) == value;
}

bool IsInHostRange(HostValue value) noexcept
{
    if (math::IsFinite(value.Number) == false)
    {
        return false;
    }
    switch (value.Type)
    {
        case HostType::Float64:
            return true;
        case HostType::Float32:
            return math::Abs(value.Number) <= MAX_BINARY32 &&
                   static_cast<float64>(static_cast<float32>(value.Number)) == value.Number;
        case HostType::Int32:
            return value.Number >= MIN_INT32 && value.Number <= MAX_INT32 && IsIntegral(value.Number) == true;
        case HostType::UInt32:
            return value.Number >= 0 && value.Number <= MAX_UINT32 && IsIntegral(value.Number) == true;
    }
    return false;
}

bool IsConversionDeclared(HostType source, ValueType type, Conversion convert) noexcept
{
    return convert == Conversion::Exact || (source == HostType::Float64 && type == ValueType::Float32);
}

bool IsFiniteWord(uint32 bits) noexcept
{
    float32 value = 0;
    std::memcpy(&value, &bits, sizeof(value));
    return math::IsFinite(value);
}

template <typename Declaration>
usize FindById(BorrowedView<const Declaration> declarations, uint32 id) noexcept
{
    for (usize i = 0; i < declarations.GetSize(); ++i)
    {
        if (declarations[i].Id == id)
        {
            return i;
        }
    }
    return ABSENT;
}
} // namespace

struct State
{
    FixedArray<Input, MAX_INPUTS> Inputs;
    FixedArray<Range, MAX_RANGES> Ranges;
    FixedArray<Branch, MAX_BRANCHES> Branches;
    FixedArray<Edge, MAX_FEEDBACK> Edges;
    usize MaximumBatchBytes = 0;
    uint32 Generation = 0;
    StaticArray<View, MAX_VIEWS> Views{};
    Batch Open{};
    StagingReport Report{};
    StaticArray<uint8, MAX_BATCH_BYTES> Bytes{};
};

Status
ConvertValue(HostValue value,
             HostType source,
             ValueType type,
             Conversion convert,
             // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): bits and rounding error are distinct named outputs
             uint32& outBits,
             float64& outError) noexcept
{
    if (value.Type != source || IsInHostRange(value) == false || IsConversionDeclared(source, type, convert) == false)
    {
        return Status::InvalidValue;
    }
    switch (type)
    {
        case ValueType::Float32: {
            if (math::Abs(value.Number) > MAX_BINARY32)
            {
                return Status::InvalidValue;
            }
            const float32 converted = static_cast<float32>(value.Number);
            const float64 error = math::Abs(static_cast<float64>(converted) - value.Number);
            if (math::IsFinite(converted) == false || (convert == Conversion::Exact && error != 0))
            {
                return Status::InvalidValue;
            }
            std::memcpy(&outBits, &converted, sizeof(outBits));
            outError = error;
            return Status::Ready;
        }
        case ValueType::Int32:
            if (value.Number < MIN_INT32 || value.Number > MAX_INT32 || IsIntegral(value.Number) == false)
            {
                return Status::InvalidValue;
            }
            outBits = static_cast<uint32>(static_cast<int32>(value.Number));
            outError = 0;
            return Status::Ready;
        case ValueType::UInt32:
            if (value.Number < 0 || value.Number > MAX_UINT32 || IsIntegral(value.Number) == false)
            {
                return Status::InvalidValue;
            }
            outBits = static_cast<uint32>(value.Number);
            outError = 0;
            return Status::Ready;
    }
    return Status::InvalidValue;
}

namespace
{
Status CompileInputs(BorrowedView<const InputDeclaration> declarations, State& inoutState) noexcept
{
    if (declarations.IsValid() == false || declarations.GetSize() > MAX_INPUTS)
    {
        return declarations.IsValid() == false ? Status::InvalidPlan : Status::Capacity;
    }
    for (usize i = 0; i < declarations.GetSize(); ++i)
    {
        const InputDeclaration& declaration = declarations[i];
        if (declaration.Id == 0 || FindById(declarations, declaration.Id) != i ||
            IsConversionDeclared(declaration.Source, declaration.Type, declaration.Convert) == false)
        {
            return Status::InvalidPlan;
        }
        Input input;
        input.Declaration = declaration;
        float64 error = 0;
        // The initial value is authored in the host type of the declaration.
        if (ConvertValue({declaration.Source, declaration.Initial},
                         declaration.Source,
                         declaration.Type,
                         declaration.Convert,
                         input.InitialBits,
                         error) != Status::Ready ||
            inoutState.Inputs.TryAdd(input) == false)
        {
            return Status::InvalidPlan;
        }
    }
    return Status::Ready;
}

Status CompileRanges(BorrowedView<const RangeDeclaration> declarations, State& inoutState) noexcept
{
    if (declarations.IsValid() == false || declarations.GetSize() > MAX_RANGES)
    {
        return declarations.IsValid() == false ? Status::InvalidPlan : Status::Capacity;
    }
    for (usize i = 0; i < declarations.GetSize(); ++i)
    {
        const RangeDeclaration& declaration = declarations[i];
        Range range;
        range.Declaration = declaration;
        range.Declaration.Fields = {};
        if (declaration.Id == 0 || FindById(declarations, declaration.Id) != i ||
            declaration.Fields.IsValid() == false || declaration.Fields.IsEmpty() == true ||
            declaration.Fields.GetSize() > MAX_RECORD_FIELDS || declaration.Count == 0 ||
            declaration.ResourceBytes == 0 || range.Fields.TryAddRange(declaration.Fields) == false)
        {
            return Status::InvalidPlan;
        }
        range.Stride = declaration.Fields.GetSize() * WORD_BYTES;
        usize bytes = 0;
        usize end = 0;
        if (declaration.Offset % range.Stride != 0 || TryMultiply(declaration.Count, range.Stride, bytes) == false ||
            TryAdd(declaration.Offset, bytes, end) == false || end > declaration.ResourceBytes)
        {
            return Status::InvalidPlan;
        }
        for (const Range& earlier : inoutState.Ranges)
        {
            if (earlier.Declaration.Resource != declaration.Resource)
            {
                continue;
            }
            if (earlier.Declaration.ResourceBytes != declaration.ResourceBytes)
            {
                return Status::InvalidPlan;
            }
            const usize earlierEnd = earlier.Declaration.Offset + earlier.Declaration.Count * earlier.Stride;
            if (declaration.Offset < earlierEnd && earlier.Declaration.Offset < end)
            {
                return Status::Conflict;
            }
        }
        if (inoutState.Ranges.TryAdd(range) == false)
        {
            return Status::Capacity;
        }
    }
    return Status::Ready;
}

Status CompileBranches(BorrowedView<const BranchDeclaration> declarations, State& inoutState) noexcept
{
    if (declarations.IsValid() == false || declarations.GetSize() > MAX_BRANCHES)
    {
        return declarations.IsValid() == false ? Status::InvalidPlan : Status::Capacity;
    }
    for (usize i = 0; i < declarations.GetSize(); ++i)
    {
        const BranchDeclaration& declaration = declarations[i];
        if (declaration.Id == 0 || FindById(declarations, declaration.Id) != i ||
            declaration.Reads.IsValid() == false || declaration.Reads.IsEmpty() == true ||
            declaration.Reads.GetSize() > MAX_BRANCH_READS)
        {
            return Status::InvalidPlan;
        }
        for (const Range& range : inoutState.Ranges)
        {
            if (range.Declaration.Resource == declaration.Result)
            {
                return Status::Conflict;
            }
        }
        for (usize other = 0; other < declarations.GetSize(); ++other)
        {
            if (other != i && declarations[other].Result == declaration.Result)
            {
                return Status::Conflict;
            }
        }
        for (const uint32 read : declaration.Reads)
        {
            // A branch may consume an earlier branch's result in the same render. Its own or a later
            // branch's result would need a value that does not exist yet.
            for (usize other = i; other < declarations.GetSize(); ++other)
            {
                if (declarations[other].Result == read)
                {
                    return Status::Cycle;
                }
            }
        }
        Branch branch;
        branch.Id = declaration.Id;
        branch.Result = declaration.Result;
        if (branch.Reads.TryAddRange(declaration.Reads) == false || inoutState.Branches.TryAdd(branch) == false)
        {
            return Status::Capacity;
        }
    }
    return Status::Ready;
}

Status CompileFeedback(BorrowedView<const FeedbackDeclaration> declarations,
                       BorrowedView<const BranchDeclaration> branches,
                       BorrowedView<const InputDeclaration> inputs,
                       State& inoutState) noexcept
{
    if (declarations.IsValid() == false || declarations.GetSize() > MAX_FEEDBACK)
    {
        return declarations.IsValid() == false ? Status::InvalidPlan : Status::Capacity;
    }
    for (usize i = 0; i < declarations.GetSize(); ++i)
    {
        const FeedbackDeclaration& declaration = declarations[i];
        if (declaration.Id == 0 || FindById(declarations, declaration.Id) != i)
        {
            return Status::InvalidPlan;
        }
        const usize branch = FindById(branches, declaration.Branch);
        if (branch == ABSENT)
        {
            return Status::MissingBranch;
        }
        const usize input = FindById(inputs, declaration.Input);
        if (input == ABSENT)
        {
            return Status::InvalidPlan;
        }
        Input& target = inoutState.Inputs[input];
        if (target.Declaration.Writer != Producer::Feedback || target.Edge != ABSENT)
        {
            return Status::Conflict;
        }
        // Restoring the initial value on every sample reset that the edge itself causes would oscillate.
        if (IsConversionDeclared(declaration.Source, target.Declaration.Type, target.Declaration.Convert) == false ||
            (target.Declaration.ShouldResetSamples == true && declaration.Reset == ResetPolicy::RestoreInitial))
        {
            return Status::InvalidPlan;
        }
        target.Edge = i;
        if (inoutState.Edges.TryAdd({declaration, input, branch}) == false)
        {
            return Status::Capacity;
        }
    }
    for (const Input& input : inoutState.Inputs)
    {
        if (input.Declaration.Writer == Producer::Feedback && input.Edge == ABSENT)
        {
            return Status::InvalidPlan;
        }
    }
    return Status::Ready;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): view ID and last render are distinct fields of one view record
void StartView(const State& state, uint32 id, uint32 lastRender, View& outView) noexcept
{
    outView = View{};
    outView.Id = id;
    outView.LastRender = lastRender;
    for (usize i = 0; i < state.Inputs.GetSize(); ++i)
    {
        outView.Values[i].Bits = state.Inputs[i].InitialBits;
    }
}

Status Poison(Batch& inoutBatch, Status failure) noexcept
{
    if (inoutBatch.IsPoisoned == false)
    {
        inoutBatch.IsPoisoned = true;
        inoutBatch.Failure = failure;
    }
    return failure;
}

usize FindView(const State& state, uint32 view) noexcept
{
    for (usize i = 0; i < state.Views.GetSize(); ++i)
    {
        if (state.Views[i].Id == view)
        {
            return i;
        }
    }
    return ABSENT;
}
} // namespace

Stager::Stager() noexcept = default;
Stager::~Stager() noexcept = default;

Status Stager::Compile(const PlanDescription& plan, uint32 generation) noexcept
{
    if (generation == 0 || generation <= mLastGeneration)
    {
        return Status::Stale;
    }
    if (plan.MaximumBatchBytes == 0 || plan.MaximumBatchBytes > MAX_BATCH_BYTES)
    {
        return Status::Capacity;
    }
    UniquePtr<State> candidate;
    candidate.Reset(new (std::nothrow) State);
    if (candidate.Get() == nullptr)
    {
        return Status::Capacity;
    }
    Status status = CompileInputs(plan.Inputs, *candidate);
    if (status == Status::Ready)
    {
        status = CompileRanges(plan.Ranges, *candidate);
    }
    if (status == Status::Ready)
    {
        status = CompileBranches(plan.Branches, *candidate);
    }
    if (status == Status::Ready)
    {
        status = CompileFeedback(plan.Feedback, plan.Branches, plan.Inputs, *candidate);
    }
    if (status != Status::Ready)
    {
        return status;
    }
    candidate->MaximumBatchBytes = plan.MaximumBatchBytes;
    candidate->Generation = generation;
    mState = Move(candidate);
    mLastGeneration = generation;
    return Status::Ready;
}

Status Stager::Begin(uint32 view, uint32 render) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidPlan;
    }
    State& state = *mState;
    if (state.Open.IsOpen == true)
    {
        return Status::Closed;
    }
    if (view == 0 || render == 0)
    {
        return Status::InvalidValue;
    }
    usize index = FindView(state, view);
    if (index == ABSENT)
    {
        index = FindView(state, 0);
        if (index == ABSENT)
        {
            return Status::Capacity;
        }
        StartView(state, view, 0, state.Views[index]);
    }
    const View& current = state.Views[index];
    if (render <= current.LastRender)
    {
        return render == current.LastRender ? Status::Late : Status::Stale;
    }
    state.Open = Batch{};
    state.Open.IsOpen = true;
    state.Open.View = index;
    state.Open.Render = render;
    return Status::Ready;
}

Status Stager::WriteInput(uint32 input, HostValue value, uint32 version) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidPlan;
    }
    State& state = *mState;
    Batch& batch = state.Open;
    if (batch.IsOpen == false)
    {
        return Status::Closed;
    }
    usize index = ABSENT;
    for (usize i = 0; i < state.Inputs.GetSize(); ++i)
    {
        if (state.Inputs[i].Declaration.Id == input)
        {
            index = i;
        }
    }
    if (index == ABSENT || state.Inputs[index].Declaration.Writer != Producer::Host)
    {
        return Poison(batch, index == ABSENT ? Status::Denied : Status::Conflict);
    }
    if (batch.Inputs[index].HasValue == true)
    {
        return Poison(batch, Status::Conflict);
    }
    if (version == 0)
    {
        return Poison(batch, Status::MissingVersion);
    }
    if (version <= state.Views[batch.View].Values[index].Version)
    {
        return Poison(batch, Status::Stale);
    }
    const InputDeclaration& declaration = state.Inputs[index].Declaration;
    Value staged;
    const Status converted =
        ConvertValue(value, declaration.Source, declaration.Type, declaration.Convert, staged.Bits, staged.Error);
    if (converted != Status::Ready)
    {
        return Poison(batch, converted);
    }
    staged.Version = version;
    batch.Inputs[index] = {true, staged};
    return Status::Ready;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): record index and read version follow the documented order
Status Stager::WriteRange(uint32 range, usize firstRecord, BorrowedView<const uint8> bytes, uint32 readVersion) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidPlan;
    }
    State& state = *mState;
    Batch& batch = state.Open;
    if (batch.IsOpen == false)
    {
        return Status::Closed;
    }
    usize index = ABSENT;
    for (usize i = 0; i < state.Ranges.GetSize(); ++i)
    {
        if (state.Ranges[i].Declaration.Id == range)
        {
            index = i;
        }
    }
    if (index == ABSENT || state.Ranges[index].Declaration.IsWritable == false)
    {
        return Poison(batch, Status::Denied);
    }
    for (const StagedRange& staged : batch.Ranges)
    {
        if (staged.Range == range)
        {
            return Poison(batch, Status::Conflict);
        }
    }
    const Range& declared = state.Ranges[index];
    if (readVersion != declared.Version)
    {
        return Poison(batch, Status::Stale);
    }
    usize end = 0;
    if (bytes.IsValid() == false || bytes.IsEmpty() == true || bytes.GetSize() % declared.Stride != 0 ||
        TryAdd(firstRecord, bytes.GetSize() / declared.Stride, end) == false || end > declared.Declaration.Count)
    {
        return Poison(batch, Status::InvalidValue);
    }
    usize total = 0;
    if (TryAdd(batch.Bytes, bytes.GetSize(), total) == false || total > state.MaximumBatchBytes)
    {
        return Poison(batch, Status::Capacity);
    }
    const usize words = bytes.GetSize() / WORD_BYTES;
    for (usize word = 0; word < words; ++word)
    {
        uint32 bits = 0;
        std::memcpy(&bits, bytes.GetDataOrNull() + word * WORD_BYTES, sizeof(bits));
        if (declared.Fields[word % declared.Fields.GetSize()] == ValueType::Float32 && IsFiniteWord(bits) == false)
        {
            return Poison(batch, Status::InvalidValue);
        }
    }
    StagedRange staged;
    staged.Range = range;
    staged.Resource = declared.Declaration.Resource;
    staged.Offset = declared.Declaration.Offset + firstRecord * declared.Stride;
    staged.Bytes = bytes.GetSize();
    staged.Data = batch.Bytes;
    staged.Version = readVersion + 1;
    if (batch.Ranges.TryAdd(staged) == false)
    {
        return Poison(batch, Status::Capacity);
    }
    // Copy before return so the caller can reuse or mutate its storage immediately.
    std::memcpy(state.Bytes.GetData() + batch.Bytes, bytes.GetDataOrNull(), bytes.GetSize());
    batch.Bytes = total;
    return Status::Ready;
}

Status Stager::RequestBranch(uint32 branch) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidPlan;
    }
    State& state = *mState;
    Batch& batch = state.Open;
    if (batch.IsOpen == false)
    {
        return Status::Closed;
    }
    for (usize i = 0; i < state.Branches.GetSize(); ++i)
    {
        if (state.Branches[i].Id == branch)
        {
            batch.BranchMask |= uint32{1} << i;
            return Status::Ready;
        }
    }
    return Poison(batch, Status::MissingBranch);
}

Status Stager::Commit(Stage& outStage) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidPlan;
    }
    State& state = *mState;
    Batch& batch = state.Open;
    if (batch.IsOpen == false)
    {
        return Status::Closed;
    }
    if (batch.IsPoisoned == true)
    {
        const Status failure = batch.Failure;
        batch = Batch{};
        ++state.Report.RejectedBatches;
        return failure;
    }
    View& view = state.Views[batch.View];
    StaticArray<Value, MAX_INPUTS> next = view.Values;
    StaticArray<Pending, MAX_FEEDBACK> feedback = view.Feedback;
    bool shouldResetSamples = false;
    for (const StagedRange& staged : batch.Ranges)
    {
        for (const Range& range : state.Ranges)
        {
            if (range.Declaration.Id == staged.Range && range.Declaration.ShouldResetSamples == true)
            {
                shouldResetSamples = true;
            }
        }
    }
    for (usize i = 0; i < state.Inputs.GetSize(); ++i)
    {
        const Input& input = state.Inputs[i];
        if (batch.Inputs[i].HasValue == true)
        {
            next[i] = batch.Inputs[i].Staged;
        }
        else if (input.Edge != ABSENT && feedback[input.Edge].HasValue == true)
        {
            next[i] = feedback[input.Edge].Delivered;
            feedback[input.Edge].HasValue = false;
        }
        if (next[i].Bits != view.Values[i].Bits && input.Declaration.ShouldResetSamples == true)
        {
            shouldResetSamples = true;
        }
    }
    if (shouldResetSamples == true)
    {
        for (usize i = 0; i < state.Edges.GetSize(); ++i)
        {
            const Edge& edge = state.Edges[i];
            if (edge.Declaration.Reset == ResetPolicy::RestoreInitial)
            {
                next[edge.Input] = Value{};
                next[edge.Input].Bits = state.Inputs[edge.Input].InitialBits;
                feedback[i].HasValue = false;
            }
        }
    }
    outStage.Generation = state.Generation;
    outStage.View = view.Id;
    outStage.Render = batch.Render;
    outStage.Inputs.Clear();
    outStage.Ranges.Clear();
    outStage.Branches.Clear();
    bool hasInputChanges = false;
    for (usize i = 0; i < state.Inputs.GetSize(); ++i)
    {
        const bool isChanged = next[i].Bits != view.Values[i].Bits;
        hasInputChanges = hasInputChanges || isChanged;
        static_cast<void>(outStage.Inputs.TryAdd({state.Inputs[i].Declaration.Id,
                                                  state.Inputs[i].Declaration.Type,
                                                  next[i].Bits,
                                                  next[i].Version,
                                                  next[i].SourceRender,
                                                  next[i].Error,
                                                  isChanged}));
    }
    for (const StagedRange& staged : batch.Ranges)
    {
        static_cast<void>(outStage.Ranges.TryAdd(staged));
        for (Range& range : state.Ranges)
        {
            if (range.Declaration.Id == staged.Range)
            {
                range.Version = staged.Version;
            }
        }
    }
    for (usize i = 0; i < state.Branches.GetSize(); ++i)
    {
        if ((batch.BranchMask & (uint32{1} << i)) != 0)
        {
            static_cast<void>(outStage.Branches.TryAdd(state.Branches[i].Id));
        }
    }
    outStage.Bytes = {state.Bytes.GetData(), batch.Bytes};
    outStage.HasInputChanges = hasInputChanges;
    outStage.ShouldResetSamples = shouldResetSamples;
    view.Values = next;
    view.Feedback = feedback;
    view.LastRender = batch.Render;
    view.History[view.NextHistory] = {batch.Render, batch.BranchMask};
    view.NextHistory = (view.NextHistory + 1) % RETAINED_RENDERS;
    ++state.Report.CommittedRenders;
    state.Report.StagedBytes += batch.Bytes;
    if (hasInputChanges == false && batch.Ranges.IsEmpty() == true && batch.BranchMask == 0)
    {
        ++state.Report.CleanRenders;
    }
    batch = Batch{};
    return Status::Ready;
}

void Stager::Abort() noexcept
{
    if (mState.Get() != nullptr)
    {
        mState->Open = Batch{};
    }
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): view, source render and edge follow the documented order
Status Stager::PublishFeedback(uint32 view, uint32 sourceRender, uint32 feedback, HostValue value) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidPlan;
    }
    State& state = *mState;
    usize edgeIndex = ABSENT;
    for (usize i = 0; i < state.Edges.GetSize(); ++i)
    {
        if (state.Edges[i].Declaration.Id == feedback)
        {
            edgeIndex = i;
        }
    }
    if (edgeIndex == ABSENT)
    {
        return Status::Denied;
    }
    const usize viewIndex = FindView(state, view);
    const Edge& edge = state.Edges[edgeIndex];
    bool isEligible = false;
    if (viewIndex != ABSENT && sourceRender != 0)
    {
        for (const Retained& retained : state.Views[viewIndex].History)
        {
            if (retained.Render == sourceRender && (retained.BranchMask & (uint32{1} << edge.Branch)) != 0)
            {
                isEligible = true;
            }
        }
    }
    if (isEligible == false || sourceRender <= state.Views[viewIndex].Feedback[edgeIndex].LastSource)
    {
        ++state.Report.FeedbackRejected;
        return Status::Stale;
    }
    const InputDeclaration& target = state.Inputs[edge.Input].Declaration;
    Value delivered;
    const Status converted =
        ConvertValue(value, edge.Declaration.Source, target.Type, target.Convert, delivered.Bits, delivered.Error);
    if (converted != Status::Ready)
    {
        ++state.Report.FeedbackRejected;
        return converted;
    }
    Pending& pending = state.Views[viewIndex].Feedback[edgeIndex];
    delivered.Version = state.Views[viewIndex].Values[edge.Input].Version + 1;
    delivered.SourceRender = sourceRender;
    pending.HasValue = true;
    pending.LastSource = sourceRender;
    pending.Delivered = delivered;
    ++state.Report.FeedbackAccepted;
    return Status::Ready;
}

Status Stager::ResetView(uint32 view) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidPlan;
    }
    State& state = *mState;
    const usize index = FindView(state, view);
    if (index == ABSENT)
    {
        return Status::Stale;
    }
    if (state.Open.IsOpen == true && state.Open.View == index)
    {
        state.Open = Batch{};
    }
    // Render serials keep increasing, so results of earlier renders can never match a retained render.
    StartView(state, view, state.Views[index].LastRender, state.Views[index]);
    return Status::Ready;
}

Status Stager::GetRangeVersion(uint32 range, uint32& outVersion) const noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidPlan;
    }
    for (const Range& declared : mState->Ranges)
    {
        if (declared.Declaration.Id == range)
        {
            outVersion = declared.Version;
            return Status::Ready;
        }
    }
    return Status::Denied;
}

StagingReport Stager::GetReport() const noexcept
{
    return mState.Get() == nullptr ? StagingReport{} : mState->Report;
}

void Stager::Reset() noexcept
{
    mState.Reset();
}
} // namespace ludus::runtime::render_script_staging
