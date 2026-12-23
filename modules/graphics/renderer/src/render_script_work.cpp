#include <ludus/graphics/renderer/render_script_work.hpp>

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <cstring>

#include "renderer_script_sum_slots.h"
#include "renderer_script_writes_slots.h"

namespace ludus::graphics::renderer
{
using namespace foundation;
using Status = rhi::RasterStatus;
namespace
{
namespace writes_slots = ludus::shaders::renderer_script_writes::slots;
namespace sum_slots = ludus::shaders::renderer_script_sum::slots;
constexpr usize WORD_BYTES = sizeof(uint32);
/// Shared with renderer_script_writes.lusl: header and segment record widths in words.
constexpr usize HEADER_WORDS = 4;
constexpr usize SEGMENT_WORDS = 4;
/// Shared with the numthreads attributes of both recipes.
constexpr uint32 WRITE_GROUP_SIZE = 64;
constexpr usize PARAMETER_WORDS = 4;
constexpr usize WRITE_BINDINGS = 2;
constexpr usize SUM_BINDINGS = 3;
/// Staged words and destination, checked together before binding.
constexpr usize UPLOAD_BUFFERS = 2;
/// Partials, result, tile parameters and final parameters owned by a sum.
constexpr usize SUM_PRIVATE_BUFFERS = 4;
/// The private buffers plus the borrowed source.
constexpr usize SUM_BUFFERS = SUM_PRIVATE_BUFFERS + 1;
/// One binding set per sum level.
constexpr usize SUM_LEVELS = 2;
/// Version indices of the imported private buffers, in SUM_PRIVATE_BUFFERS order.
constexpr usize PARTIALS_VERSION = 0;
constexpr usize RESULT_VERSION = 1;
constexpr usize TILE_PARAMETERS_VERSION = 2;
constexpr usize FINAL_PARAMETERS_VERSION = 3;
/// Segment record fields of renderer_script_writes.lusl.
constexpr usize SEGMENT_DESTINATION = 0;
constexpr usize SEGMENT_PAYLOAD = 1;
constexpr usize SEGMENT_COUNT = 2;
constexpr usize SEGMENT_FIRST = 3;
/// Header fields of renderer_script_writes.lusl.
constexpr usize HEADER_SEGMENTS = 0;
constexpr usize HEADER_TOTAL = 1;
constexpr usize HEADER_DESTINATION = 2;
constexpr const char* WRITE_PASS = "Apply script writes";
constexpr const char* TILE_PASS = "Script sum tiles";
constexpr const char* FINAL_PASS = "Script sum result";

bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}

bool HasBinding(const rhi::RasterShaderDescription& shader, uint32 slot, rhi::RasterBindingKind kind) noexcept
{
    usize matches = 0;
    for (const rhi::RasterBinding& binding : shader.Bindings)
    {
        if (binding.Binding == slot && binding.Kind == kind && binding.Visibility == rhi::RasterVisibility::Compute)
        {
            ++matches;
        }
    }
    return matches == 1;
}

/// Wait for every handle without blocking: Ready only when all are Ready.
template <typename Handle>
Status GetCombinedStatus(rhi::DeviceHandle device, BorrowedView<const Handle> handles) noexcept
{
    for (const Handle& handle : handles)
    {
        const Status status = rhi::GetStatus(device, handle);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    return Status::Ready;
}

Status CreateWords(rhi::DeviceHandle device, BorrowedView<const uint32> words, rhi::BufferHandle& outBuffer) noexcept
{
    return rhi::CreateBuffer(device,
                             {rhi::BufferRole::Storage, words.GetSize() * WORD_BYTES},
                             {reinterpret_cast<const uint8*>(words.GetDataOrNull()), words.GetSize() * WORD_BYTES},
                             outBuffer);
}

Status ImportAll(rhi::DeviceHandle device,
                 rhi::OrderedGraph graph,
                 BorrowedView<const rhi::BufferHandle> buffers,
                 BorrowedView<rhi::GraphVersion> outVersions) noexcept
{
    for (usize i = 0; i < buffers.GetSize(); ++i)
    {
        const Status status = rhi::ImportGraphBuffer(device, graph, buffers[i], outVersions[i]);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    return Status::Ready;
}
} // namespace

RenderScriptPrograms::RenderScriptPrograms() noexcept = default;
RenderScriptPrograms::~RenderScriptPrograms() noexcept
{
    Reset();
}

Status RenderScriptPrograms::Initialize(rhi::DeviceHandle device,
                                        const rhi::RasterShaderDescription& writes,
                                        const rhi::RasterShaderDescription& sum) noexcept
{
    if (mStatus != Status::NotReady)
    {
        return Status::InvalidDescription;
    }
    if (writes.Artifact.Stage != rhi::ShaderStage::Compute || sum.Artifact.Stage != rhi::ShaderStage::Compute ||
        writes.Bindings.GetSize() != WRITE_BINDINGS || sum.Bindings.GetSize() != SUM_BINDINGS ||
        HasBinding(writes, writes_slots::STAGED, rhi::RasterBindingKind::StorageRead) == false ||
        HasBinding(writes, writes_slots::DESTINATION, rhi::RasterBindingKind::StorageReadWrite) == false ||
        HasBinding(sum, sum_slots::PARAMETERS, rhi::RasterBindingKind::StorageRead) == false ||
        HasBinding(sum, sum_slots::SOURCE, rhi::RasterBindingKind::StorageRead) == false ||
        HasBinding(sum, sum_slots::SUMS, rhi::RasterBindingKind::StorageReadWrite) == false)
    {
        return Status::InvalidDescription;
    }
    rhi::ComputeCapabilities capabilities;
    Status status = rhi::GetComputeCapabilities(device, capabilities);
    if (status != Status::Ready)
    {
        return status == Status::Unsupported ? status : Status::NotReady;
    }
    mDevice = device;
    status = rhi::CreateBindingLayout(device, writes.Bindings, mWrites.Layout);
    if (IsAccepted(status) == true)
    {
        status = rhi::CreateRasterShader(device, writes, mWrites.Shader);
    }
    if (IsAccepted(status) == true)
    {
        status = rhi::CreateBindingLayout(device, sum.Bindings, mSum.Layout);
    }
    if (IsAccepted(status) == true)
    {
        status = rhi::CreateRasterShader(device, sum, mSum.Shader);
    }
    if (IsAccepted(status) == false)
    {
        Reset();
        return status;
    }
    mStatus = Status::Pending;
    return Poll();
}

Status RenderScriptPrograms::pollProgram(Program& inoutProgram) noexcept
{
    Status status = rhi::GetStatus(mDevice, inoutProgram.Shader);
    if (status == Status::Ready)
    {
        status = rhi::GetStatus(mDevice, inoutProgram.Layout);
    }
    if (status != Status::Ready)
    {
        return status;
    }
    if (rhi::GetStatus(mDevice, inoutProgram.Pipeline) == Status::InvalidHandle)
    {
        status = rhi::CreateComputePipeline(mDevice, {inoutProgram.Shader, inoutProgram.Layout}, inoutProgram.Pipeline);
        if (IsAccepted(status) == false)
        {
            return status;
        }
    }
    return rhi::GetStatus(mDevice, inoutProgram.Pipeline);
}

Status RenderScriptPrograms::Poll() noexcept
{
    if (mStatus != Status::Pending)
    {
        return mStatus;
    }
    Status status = pollProgram(mWrites);
    if (status == Status::Ready)
    {
        status = pollProgram(mSum);
    }
    if (IsAccepted(status) == false)
    {
        Reset();
        return status;
    }
    mStatus = status;
    return status;
}

void RenderScriptPrograms::destroyProgram(Program& inoutProgram) noexcept
{
    static_cast<void>(rhi::Destroy(mDevice, inoutProgram.Pipeline));
    static_cast<void>(rhi::Destroy(mDevice, inoutProgram.Layout));
    static_cast<void>(rhi::Destroy(mDevice, inoutProgram.Shader));
    inoutProgram = Program{};
}

void RenderScriptPrograms::Reset() noexcept
{
    destroyProgram(mWrites);
    destroyProgram(mSum);
    mDevice = {};
    mStatus = Status::NotReady;
}

RenderScriptUpload::RenderScriptUpload() noexcept = default;
RenderScriptUpload::~RenderScriptUpload() noexcept
{
    Reset();
}

Status RenderScriptUpload::Prepare(const RenderScriptPrograms& programs,
                                   rhi::BufferHandle destination,
                                   usize destinationBytes,
                                   BorrowedView<const RenderScriptSegment> segments) noexcept
{
    Reset();
    if (programs.mStatus != Status::Ready)
    {
        return Status::NotReady;
    }
    if (segments.IsValid() == false || segments.IsEmpty() == true || segments.GetSize() > RENDER_SCRIPT_MAX_SEGMENTS ||
        destinationBytes == 0 || destinationBytes % WORD_BYTES != 0 || destinationBytes / WORD_BYTES > ~uint32{0})
    {
        return segments.GetSize() > RENDER_SCRIPT_MAX_SEGMENTS ? Status::CapacityExceeded : Status::InvalidDescription;
    }
    usize payloadBytes = 0;
    for (usize i = 0; i < segments.GetSize(); ++i)
    {
        const RenderScriptSegment& segment = segments[i];
        usize end = 0;
        if (segment.Bytes.IsValid() == false || segment.Bytes.IsEmpty() == true || segment.Offset % WORD_BYTES != 0 ||
            segment.Bytes.GetSize() % WORD_BYTES != 0 ||
            TryAdd(segment.Offset, segment.Bytes.GetSize(), end) == false || end > destinationBytes)
        {
            return Status::InvalidDescription;
        }
        // One writer per destination word: overlapping segments would race inside the pass.
        for (usize earlier = 0; earlier < i; ++earlier)
        {
            const RenderScriptSegment& other = segments[earlier];
            if (segment.Offset < other.Offset + other.Bytes.GetSize() && other.Offset < end)
            {
                return Status::InvalidDescription;
            }
        }
        if (TryAdd(payloadBytes, segment.Bytes.GetSize(), payloadBytes) == false ||
            payloadBytes > RENDER_SCRIPT_MAX_UPLOAD_BYTES)
        {
            return Status::CapacityExceeded;
        }
    }
    const usize payloadWord = HEADER_WORDS + segments.GetSize() * SEGMENT_WORDS;
    const usize totalWords = payloadBytes / WORD_BYTES;
    mWords.Clear();
    if (mWords.TryResize(payloadWord + totalWords, uint32{0}) == false)
    {
        return Status::OutOfMemory;
    }
    mWords[HEADER_SEGMENTS] = static_cast<uint32>(segments.GetSize());
    mWords[HEADER_TOTAL] = static_cast<uint32>(totalWords);
    mWords[HEADER_DESTINATION] = static_cast<uint32>(destinationBytes / WORD_BYTES);
    usize firstWord = 0;
    for (usize i = 0; i < segments.GetSize(); ++i)
    {
        const RenderScriptSegment& segment = segments[i];
        const usize words = segment.Bytes.GetSize() / WORD_BYTES;
        const usize record = HEADER_WORDS + i * SEGMENT_WORDS;
        mWords[record + SEGMENT_DESTINATION] = static_cast<uint32>(segment.Offset / WORD_BYTES);
        mWords[record + SEGMENT_PAYLOAD] = static_cast<uint32>(payloadWord + firstWord);
        mWords[record + SEGMENT_COUNT] = static_cast<uint32>(words);
        mWords[record + SEGMENT_FIRST] = static_cast<uint32>(firstWord);
        std::memcpy(mWords.GetData() + payloadWord + firstWord, segment.Bytes.GetDataOrNull(), segment.Bytes.GetSize());
        firstWord += words;
    }
    mDevice = programs.mDevice;
    mLayout = programs.mWrites.Layout;
    mPipeline = programs.mWrites.Pipeline;
    mDestination = destination;
    mDestinationBytes = destinationBytes;
    mGroups = static_cast<uint32>((totalWords + WRITE_GROUP_SIZE - 1) / WRITE_GROUP_SIZE);
    const Status status = CreateWords(mDevice, {mWords.GetData(), mWords.GetSize()}, mStaged);
    if (IsAccepted(status) == false)
    {
        Reset();
        return status;
    }
    mStatus = Status::Pending;
    return Poll();
}

Status RenderScriptUpload::Poll() noexcept
{
    if (mStatus != Status::Pending)
    {
        return mStatus;
    }
    const StaticArray<rhi::BufferHandle, UPLOAD_BUFFERS> buffers{{mStaged, mDestination}};
    Status status = GetCombinedStatus<rhi::BufferHandle>(mDevice, {buffers.GetData(), buffers.GetSize()});
    if (status == Status::Ready && rhi::GetStatus(mDevice, mBindings) == Status::InvalidHandle)
    {
        const StaticArray<rhi::RasterBindingResource, WRITE_BINDINGS> resources{{
            {writes_slots::STAGED, mStaged, 0, mWords.GetSize() * WORD_BYTES},
            {writes_slots::DESTINATION, mDestination, 0, mDestinationBytes},
        }};
        status = rhi::CreateBindingSet(mDevice, mLayout, {resources.GetData(), resources.GetSize()}, mBindings);
    }
    if (status == Status::Ready)
    {
        status = rhi::GetStatus(mDevice, mBindings);
    }
    if (IsAccepted(status) == false)
    {
        Reset();
        return status;
    }
    mStatus = status;
    return status;
}

Status RenderScriptUpload::Append(rhi::OrderedGraph graph,
                                  rhi::GraphVersion destination,
                                  rhi::GraphVersion& outDestination) const noexcept
{
    if (mStatus != Status::Ready)
    {
        return mStatus == Status::Pending ? Status::NotReady : mStatus;
    }
    rhi::GraphVersion staged;
    rhi::GraphVersion next;
    // Version first: a stale destination (a second producer of one version) is rejected before the graph changes.
    Status status = rhi::NextGraphVersion(mDevice, graph, destination, next);
    if (status == Status::Ready)
    {
        status = rhi::ImportGraphBuffer(mDevice, graph, mStaged, staged);
    }
    if (status != Status::Ready)
    {
        return status;
    }
    const StaticArray<rhi::GraphUse, WRITE_BINDINGS> uses{{
        {staged, rhi::GraphAccessMode::StorageRead, 0, mWords.GetSize() * WORD_BYTES, rhi::RasterVisibility::Compute},
        {next, rhi::GraphAccessMode::StorageReadWrite, 0, mDestinationBytes, rhi::RasterVisibility::Compute},
    }};
    const rhi::ComputeDispatch dispatch{mPipeline, mBindings, {mGroups, 1, 1}};
    rhi::GraphPassDescription pass;
    pass.Name = WRITE_PASS;
    pass.Dispatch = &dispatch;
    pass.Uses = uses.GetData();
    pass.UseCount = uses.GetSize();
    status = rhi::AddGraphPass(mDevice, graph, pass);
    if (status == Status::Ready)
    {
        outDestination = next;
    }
    return status;
}

usize RenderScriptUpload::GetStagedBytes() const noexcept
{
    return mStatus == Status::NotReady ? 0 : mWords.GetSize() * WORD_BYTES;
}

void RenderScriptUpload::Reset() noexcept
{
    static_cast<void>(rhi::Destroy(mDevice, mBindings));
    static_cast<void>(rhi::Destroy(mDevice, mStaged));
    mBindings = {};
    mStaged = {};
    mDestination = {};
    mLayout = {};
    mPipeline = {};
    mDevice = {};
    mDestinationBytes = 0;
    mGroups = 0;
    mStatus = Status::NotReady;
}

RenderScriptSum::RenderScriptSum() noexcept = default;
RenderScriptSum::~RenderScriptSum() noexcept
{
    Reset();
}

Status RenderScriptSum::Initialize(const RenderScriptPrograms& programs,
                                   rhi::BufferHandle source,
                                   uint32 elementCount) noexcept
{
    Reset();
    if (programs.mStatus != Status::Ready)
    {
        return Status::NotReady;
    }
    if (elementCount == 0)
    {
        return Status::InvalidDescription;
    }
    const uint32 groups = (elementCount - 1) / RENDER_SCRIPT_SUM_ELEMENTS_PER_GROUP + 1;
    if (groups > RENDER_SCRIPT_SUM_MAX_GROUPS)
    {
        return Status::CapacityExceeded;
    }
    mDevice = programs.mDevice;
    mLayout = programs.mSum.Layout;
    mPipeline = programs.mSum.Pipeline;
    mSource = source;
    mElements = elementCount;
    mGroups = groups;
    const StaticArray<uint32, PARAMETER_WORDS> tile{{elementCount, RENDER_SCRIPT_SUM_ELEMENTS_PER_GROUP, 0, 0}};
    const StaticArray<uint32, PARAMETER_WORDS> reduce{{groups, groups, 0, 0}};
    Array<uint32> zeros;
    Status status = zeros.TryResize(groups, uint32{0}) == true ? Status::Ready : Status::OutOfMemory;
    if (status == Status::Ready)
    {
        status = CreateWords(mDevice, {zeros.GetData(), zeros.GetSize()}, mPartials);
    }
    if (IsAccepted(status) == true)
    {
        status = CreateWords(mDevice, {zeros.GetData(), 1}, mResult);
    }
    if (IsAccepted(status) == true)
    {
        status = CreateWords(mDevice, {tile.GetData(), tile.GetSize()}, mTileParameters);
    }
    if (IsAccepted(status) == true)
    {
        status = CreateWords(mDevice, {reduce.GetData(), reduce.GetSize()}, mFinalParameters);
    }
    if (IsAccepted(status) == false)
    {
        Reset();
        return status;
    }
    mStatus = Status::Pending;
    return Poll();
}

Status RenderScriptSum::Poll() noexcept
{
    if (mStatus != Status::Pending)
    {
        return mStatus;
    }
    const StaticArray<rhi::BufferHandle, SUM_BUFFERS> buffers{
        {mSource, mPartials, mResult, mTileParameters, mFinalParameters}};
    Status status = GetCombinedStatus<rhi::BufferHandle>(mDevice, {buffers.GetData(), buffers.GetSize()});
    const usize parameterBytes = PARAMETER_WORDS * WORD_BYTES;
    if (status == Status::Ready && rhi::GetStatus(mDevice, mTileBindings) == Status::InvalidHandle)
    {
        const StaticArray<rhi::RasterBindingResource, SUM_BINDINGS> resources{{
            {sum_slots::PARAMETERS, mTileParameters, 0, parameterBytes},
            {sum_slots::SOURCE, mSource, 0, usize{mElements} * WORD_BYTES},
            {sum_slots::SUMS, mPartials, 0, usize{mGroups} * WORD_BYTES},
        }};
        status = rhi::CreateBindingSet(mDevice, mLayout, {resources.GetData(), resources.GetSize()}, mTileBindings);
    }
    if (status == Status::Ready && rhi::GetStatus(mDevice, mFinalBindings) == Status::InvalidHandle)
    {
        const StaticArray<rhi::RasterBindingResource, SUM_BINDINGS> resources{{
            {sum_slots::PARAMETERS, mFinalParameters, 0, parameterBytes},
            {sum_slots::SOURCE, mPartials, 0, usize{mGroups} * WORD_BYTES},
            {sum_slots::SUMS, mResult, 0, WORD_BYTES},
        }};
        status = rhi::CreateBindingSet(mDevice, mLayout, {resources.GetData(), resources.GetSize()}, mFinalBindings);
    }
    if (status == Status::Ready)
    {
        const StaticArray<rhi::BindingSetHandle, SUM_LEVELS> sets{{mTileBindings, mFinalBindings}};
        status = GetCombinedStatus<rhi::BindingSetHandle>(mDevice, {sets.GetData(), sets.GetSize()});
    }
    if (IsAccepted(status) == false)
    {
        Reset();
        return status;
    }
    mStatus = status;
    return status;
}

Status
RenderScriptSum::Append(rhi::OrderedGraph graph, rhi::GraphVersion source, rhi::GraphVersion& outResult) const noexcept
{
    if (mStatus != Status::Ready)
    {
        return mStatus == Status::Pending ? Status::NotReady : mStatus;
    }
    // Partials, result, tile parameters and final parameters, in that order.
    const StaticArray<rhi::BufferHandle, SUM_PRIVATE_BUFFERS> buffers{
        {mPartials, mResult, mTileParameters, mFinalParameters}};
    StaticArray<rhi::GraphVersion, SUM_PRIVATE_BUFFERS> versions{};
    Status status =
        ImportAll(mDevice, graph, {buffers.GetData(), buffers.GetSize()}, {versions.GetData(), versions.GetSize()});
    rhi::GraphVersion partials;
    rhi::GraphVersion result;
    if (status == Status::Ready)
    {
        status = rhi::NextGraphVersion(mDevice, graph, versions[PARTIALS_VERSION], partials);
    }
    if (status == Status::Ready)
    {
        status = rhi::NextGraphVersion(mDevice, graph, versions[RESULT_VERSION], result);
    }
    if (status != Status::Ready)
    {
        return status;
    }
    const usize parameterBytes = PARAMETER_WORDS * WORD_BYTES;
    const usize partialBytes = usize{mGroups} * WORD_BYTES;
    const StaticArray<rhi::GraphUse, SUM_BINDINGS> tileUses{{
        {versions[TILE_PARAMETERS_VERSION],
         rhi::GraphAccessMode::StorageRead,
         0,
         parameterBytes,
         rhi::RasterVisibility::Compute},
        {source, rhi::GraphAccessMode::StorageRead, 0, usize{mElements} * WORD_BYTES, rhi::RasterVisibility::Compute},
        {partials, rhi::GraphAccessMode::StorageReadWrite, 0, partialBytes, rhi::RasterVisibility::Compute},
    }};
    const StaticArray<rhi::GraphUse, SUM_BINDINGS> finalUses{{
        {versions[FINAL_PARAMETERS_VERSION],
         rhi::GraphAccessMode::StorageRead,
         0,
         parameterBytes,
         rhi::RasterVisibility::Compute},
        {partials, rhi::GraphAccessMode::StorageRead, 0, partialBytes, rhi::RasterVisibility::Compute},
        {result, rhi::GraphAccessMode::StorageReadWrite, 0, WORD_BYTES, rhi::RasterVisibility::Compute},
    }};
    const rhi::ComputeDispatch tile{mPipeline, mTileBindings, {mGroups, 1, 1}};
    const rhi::ComputeDispatch reduce{mPipeline, mFinalBindings, {1, 1, 1}};
    rhi::GraphPassDescription pass;
    pass.Name = TILE_PASS;
    pass.Dispatch = &tile;
    pass.Uses = tileUses.GetData();
    pass.UseCount = tileUses.GetSize();
    status = rhi::AddGraphPass(mDevice, graph, pass);
    if (status != Status::Ready)
    {
        return status;
    }
    pass.Name = FINAL_PASS;
    pass.Dispatch = &reduce;
    pass.Uses = finalUses.GetData();
    pass.UseCount = finalUses.GetSize();
    status = rhi::AddGraphPass(mDevice, graph, pass);
    if (status == Status::Ready)
    {
        outResult = result;
    }
    return status;
}

Status RenderScriptSum::GetResult(rhi::BufferHandle& outBuffer) const noexcept
{
    if (mStatus != Status::Ready)
    {
        return mStatus == Status::Pending ? Status::NotReady : mStatus;
    }
    outBuffer = mResult;
    return Status::Ready;
}

uint32 RenderScriptSum::GetGroupCount() const noexcept
{
    return mStatus == Status::NotReady ? 0 : mGroups;
}

void RenderScriptSum::Reset() noexcept
{
    static_cast<void>(rhi::Destroy(mDevice, mTileBindings));
    static_cast<void>(rhi::Destroy(mDevice, mFinalBindings));
    static_cast<void>(rhi::Destroy(mDevice, mPartials));
    static_cast<void>(rhi::Destroy(mDevice, mResult));
    static_cast<void>(rhi::Destroy(mDevice, mTileParameters));
    static_cast<void>(rhi::Destroy(mDevice, mFinalParameters));
    mTileBindings = {};
    mFinalBindings = {};
    mPartials = {};
    mResult = {};
    mTileParameters = {};
    mFinalParameters = {};
    mSource = {};
    mLayout = {};
    mPipeline = {};
    mDevice = {};
    mElements = 0;
    mGroups = 0;
    mStatus = Status::NotReady;
}
} // namespace ludus::graphics::renderer
