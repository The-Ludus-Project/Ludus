#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/math/summation.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/result_readback.hpp>

#include <cstring>

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
constexpr usize WORD_BYTES = 4;
constexpr usize TEXEL_BYTES = 4;
/// The RHI stages texture readback rows at this pitch (lifetime.h RequestTextureReadback).
constexpr usize STAGING_ROW_ALIGNMENT = 256;
constexpr float64 UNORM8_MAXIMUM = 255.0;

usize GetElementBytes(ReadbackElement element) noexcept
{
    return element == ReadbackElement::Unorm8 ? 1 : WORD_BYTES;
}

ReadbackStatus Translate(rhi::RasterStatus status) noexcept
{
    switch (status)
    {
        case rhi::RasterStatus::Ready:
            return ReadbackStatus::Ready;
        case rhi::RasterStatus::Pending:
        case rhi::RasterStatus::NotReady:
            return ReadbackStatus::Pending;
        case rhi::RasterStatus::CapacityExceeded:
        case rhi::RasterStatus::OutOfMemory:
        case rhi::RasterStatus::IdentityExhausted:
            return ReadbackStatus::Capacity;
        case rhi::RasterStatus::Unsupported:
            return ReadbackStatus::Unsupported;
        case rhi::RasterStatus::InvalidHandle:
        case rhi::RasterStatus::InvalidState:
        case rhi::RasterStatus::InvalidDescription:
            return ReadbackStatus::InvalidRequest;
        case rhi::RasterStatus::DeviceLost:
            return ReadbackStatus::DeviceLost;
        case rhi::RasterStatus::Failed:
            break;
    }
    return ReadbackStatus::Failed;
}

/// Bytes one source copies, or false for a malformed source.
bool GetSourceBytes(const ReadbackSource& source, usize& outBytes) noexcept
{
    if (source.Kind == ReadbackSourceKind::Buffer)
    {
        usize end = 0;
        if (source.Size == 0 || source.Size % WORD_BYTES != 0 || source.Offset % WORD_BYTES != 0 ||
            TryAdd(source.Offset, source.Size, end) == false)
        {
            return false;
        }
        outBytes = source.Size;
        return true;
    }
    if (source.Kind != ReadbackSourceKind::Texture)
    {
        return false;
    }
    const rhi::TextureRegion& region = source.Region;
    uint32 right = 0;
    uint32 bottom = 0;
    usize texels = 0;
    usize bytes = 0;
    if (region.Width == 0 || region.Height == 0 || TryAdd(region.X, region.Width, right) == false ||
        TryAdd(region.Y, region.Height, bottom) == false ||
        TryMultiply(static_cast<usize>(region.Width), static_cast<usize>(region.Height), texels) == false ||
        TryMultiply(texels, TEXEL_BYTES, bytes) == false)
    {
        return false;
    }
    outBytes = bytes;
    return true;
}

/// Bytes a valid source occupies in one RHI readback slice: texture rows are padded to the staging pitch.
bool GetSliceBytes(const ReadbackSource& source, usize& outBytes) noexcept
{
    if (source.Kind != ReadbackSourceKind::Texture)
    {
        return GetSourceBytes(source, outBytes);
    }
    const usize rowBytes = static_cast<usize>(source.Region.Width) * TEXEL_BYTES;
    usize paddedRow = 0;
    if (TryAdd(rowBytes, STAGING_ROW_ALIGNMENT - 1, paddedRow) == false)
    {
        return false;
    }
    paddedRow -= paddedRow % STAGING_ROW_ALIGNMENT;
    return TryMultiply(paddedRow, static_cast<usize>(source.Region.Height), outBytes);
}

/// Whether a field's elements lie inside a copied source of the given bytes.
bool IsFieldInside(const ReadbackField& field, usize sourceBytes) noexcept
{
    const usize elementBytes = GetElementBytes(field.Element);
    if (field.Count == 0 || (field.Reduction == ReadbackReduction::Value && field.Count != 1) ||
        (field.Count > 1 && field.Stride < elementBytes))
    {
        return false;
    }
    if (elementBytes == WORD_BYTES && (field.Offset % WORD_BYTES != 0 || field.Stride % WORD_BYTES != 0))
    {
        return false;
    }
    usize span = 0;
    usize last = 0;
    usize end = 0;
    return TryMultiply(static_cast<usize>(field.Count - 1), field.Stride, span) == true &&
           TryAdd(field.Offset, span, last) == true && TryAdd(last, elementBytes, end) == true && end <= sourceBytes;
}

float64 DecodeElement(ReadbackElement element, const uint8* bytes) noexcept
{
    if (element == ReadbackElement::Unorm8)
    {
        return static_cast<float64>(bytes[0]) / UNORM8_MAXIMUM;
    }
    uint32 word = 0;
    (void)TryReadLittleEndian(BorrowedView<const uint8>{bytes, WORD_BYTES}, word);
    if (element == ReadbackElement::UInt32)
    {
        return static_cast<float64>(word);
    }
    if (element == ReadbackElement::Int32)
    {
        int32 signedWord = 0;
        std::memcpy(&signedWord, &word, sizeof(signedWord));
        return static_cast<float64>(signedWord);
    }
    float32 single = 0;
    std::memcpy(&single, &word, sizeof(single));
    return static_cast<float64>(single);
}

float64 Reduce(const ReadbackField& field, const uint8* bytes) noexcept
{
    if (field.Reduction == ReadbackReduction::Value)
    {
        return DecodeElement(field.Element, bytes + field.Offset);
    }
    math::CompensatedSum sum;
    usize offset = field.Offset;
    for (uint32 i = 0; i < field.Count; ++i)
    {
        sum.Add(DecodeElement(field.Element, bytes + offset));
        offset += field.Stride;
    }
    return sum.GetResult();
}

bool IsTerminal(rhi::RasterStatus status) noexcept
{
    return status != rhi::RasterStatus::Ready && status != rhi::RasterStatus::Pending;
}

uint32 GetMipExtent(uint32 extent, uint32 mip) noexcept
{
    const uint32 shifted = extent >> mip;
    return shifted == 0 ? 1 : shifted;
}
} // namespace

ResultReadback::~ResultReadback() noexcept
{
    Reset();
}

ReadbackStatus ResultReadback::Initialize(rhi::DeviceHandle device, const ReadbackBudget& budget) noexcept
{
    Reset();
    if (budget.Sets == 0 || budget.Sets > MAX_READBACK_SETS)
    {
        return ReadbackStatus::InvalidRequest;
    }
    rhi::LifetimeCapabilities capabilities;
    const rhi::RasterStatus status = rhi::GetLifetimeCapabilities(device, capabilities);
    if (status != rhi::RasterStatus::Ready)
    {
        return status == rhi::RasterStatus::DeviceLost ? ReadbackStatus::DeviceLost : ReadbackStatus::Failed;
    }
    usize deviceBytes = 0;
    if (capabilities.TransferBytes == 0 || capabilities.TransfersPerDirection == 0 ||
        TryMultiply(capabilities.TransferBytes, static_cast<usize>(capabilities.TransfersPerDirection), deviceBytes) ==
            false)
    {
        return ReadbackStatus::Unsupported;
    }
    // The decode scratch holds one source at a time; allocate it here, never on the service path.
    if (mScratch.GetSize() < capabilities.TransferBytes && mScratch.TryResize(capabilities.TransferBytes) == false)
    {
        return ReadbackStatus::Capacity;
    }
    mDevice = device;
    mBudget = budget;
    mSliceBytes = capabilities.TransferBytes;
    mByteLimit = budget.Bytes == 0 || budget.Bytes > deviceBytes ? deviceBytes : budget.Bytes;
    mReport = {};
    mIsInitialized = true;
    return ReadbackStatus::Ready;
}

ReadbackStatus ResultReadback::Measure(const ReadbackRequest& request, usize& outBytes) noexcept
{
    const ReadbackIdentity& identity = request.Identity;
    if (identity.Owner == 0 || identity.View == 0 || identity.Request == 0 || request.Sources.IsValid() == false ||
        request.Fields.IsValid() == false || request.Sources.IsEmpty() == true || request.Fields.IsEmpty() == true ||
        request.Sources.GetSize() > MAX_READBACK_SOURCES || request.Fields.GetSize() > MAX_READBACK_FIELDS)
    {
        return ReadbackStatus::InvalidRequest;
    }
    usize total = 0;
    for (const ReadbackSource& source : request.Sources)
    {
        usize bytes = 0;
        if (source.Kind != ReadbackSourceKind::Buffer && source.Kind != ReadbackSourceKind::Texture)
        {
            return ReadbackStatus::Unsupported;
        }
        if (GetSourceBytes(source, bytes) == false || TryAdd(total, bytes, total) == false)
        {
            return ReadbackStatus::InvalidRequest;
        }
    }
    for (const ReadbackField& field : request.Fields)
    {
        if (field.Element > ReadbackElement::Unorm8 || field.Reduction > ReadbackReduction::Sum)
        {
            return ReadbackStatus::Unsupported;
        }
        usize sourceBytes = 0;
        if (field.Source >= request.Sources.GetSize() ||
            GetSourceBytes(request.Sources[field.Source], sourceBytes) == false ||
            IsFieldInside(field, sourceBytes) == false)
        {
            return ReadbackStatus::InvalidRequest;
        }
    }
    outBytes = total;
    return ReadbackStatus::Ready;
}

bool ResultReadback::HasOutstanding(uint64 owner, uint32 stream, uint32 view) const noexcept
{
    for (const Set& set : mSets)
    {
        if (set.Identity.Owner == owner && set.Identity.Stream == stream && set.Identity.View == view)
        {
            return true;
        }
    }
    return false;
}

ReadbackStatus ResultReadback::Request(const ReadbackRequest& request) noexcept
{
    if (mIsInitialized == false)
    {
        return ReadbackStatus::InvalidRequest;
    }
    usize bytes = 0;
    const ReadbackStatus measured = Measure(request, bytes);
    if (measured != ReadbackStatus::Ready)
    {
        return measured;
    }
    const ReadbackIdentity& identity = request.Identity;
    if (HasOutstanding(identity.Owner, identity.Stream, identity.View) == true)
    {
        ++mReport.SkippedRequests;
        return ReadbackStatus::Busy;
    }
    for (const Set& set : mSets)
    {
        if (set.Identity.Owner == identity.Owner && set.Identity.Request == identity.Request)
        {
            return ReadbackStatus::InvalidRequest;
        }
    }
    bool hasOversizedSource = false;
    for (const ReadbackSource& source : request.Sources)
    {
        usize sliceBytes = 0;
        hasOversizedSource =
            hasOversizedSource == true || GetSliceBytes(source, sliceBytes) == false || sliceBytes > mSliceBytes;
    }
    if (mSets.GetSize() >= mBudget.Sets || bytes > mByteLimit - mReport.ReservedBytes || hasOversizedSource == true)
    {
        ++mReport.CapacityRejections;
        return ReadbackStatus::Capacity;
    }
    // Check every texture before ordering any copy, so an unsupported source issues no device work.
    for (const ReadbackSource& source : request.Sources)
    {
        if (source.Kind != ReadbackSourceKind::Texture)
        {
            continue;
        }
        rhi::TextureDescription description;
        const rhi::RasterStatus described = rhi::GetTextureDescription(mDevice, source.Texture, description);
        if (described != rhi::RasterStatus::Ready)
        {
            return Translate(described);
        }
        if ((description.Format != rhi::RasterFormat::Rgba8Unorm &&
             description.Format != rhi::RasterFormat::Rgba8Srgb) ||
            description.Dimension != rhi::TextureDimension::D2)
        {
            return ReadbackStatus::Unsupported;
        }
        const rhi::TextureRegion& region = source.Region;
        if (region.Mip >= description.MipLevels ||
            region.X + region.Width > GetMipExtent(description.Width, region.Mip) ||
            region.Y + region.Height > GetMipExtent(description.Height, region.Mip))
        {
            return ReadbackStatus::InvalidRequest;
        }
    }
    Set candidate;
    candidate.Identity = identity;
    candidate.CopiedBytes = bytes;
    for (const ReadbackSource& source : request.Sources)
    {
        usize sourceBytes = 0;
        (void)GetSourceBytes(source, sourceBytes);
        rhi::ReadbackTicket ticket;
        const rhi::RasterStatus issued =
            source.Kind == ReadbackSourceKind::Buffer
                ? rhi::RequestBufferReadback(mDevice, source.Buffer, source.Offset, source.Size, ticket)
                : rhi::RequestTextureReadback(mDevice,
                                              source.Texture,
                                              source.Region,
                                              static_cast<usize>(source.Region.Width) * TEXEL_BYTES,
                                              ticket);
        if (issued != rhi::RasterStatus::Pending)
        {
            // All or nothing: drop the copies already ordered for this set.
            for (rhi::ReadbackTicket& issuedTicket : candidate.Tickets)
            {
                (void)rhi::Release(mDevice, issuedTicket);
            }
            const ReadbackStatus status = Translate(issued);
            if (status == ReadbackStatus::Capacity)
            {
                ++mReport.CapacityRejections;
            }
            return status == ReadbackStatus::Pending || status == ReadbackStatus::Ready ? ReadbackStatus::Failed
                                                                                        : status;
        }
        (void)candidate.Tickets.TryAdd(ticket);
        (void)candidate.Bytes.TryAdd(sourceBytes);
    }
    (void)candidate.Fields.TryAddRange(request.Fields);
    candidate.StartNanoseconds = time::Now().Nanoseconds;
    (void)mSets.TryAdd(Move(candidate));
    ++mReport.RequestedSets;
    mReport.CopiedBytes += bytes;
    mReport.ReservedBytes += bytes;
    ++mReport.OutstandingSets;
    return ReadbackStatus::Pending;
}

void ResultReadback::release(Set& inoutSet) noexcept
{
    for (rhi::ReadbackTicket& ticket : inoutSet.Tickets)
    {
        // After device loss or shutdown the RHI already retired the slice; the stale ticket is dropped.
        (void)rhi::Release(mDevice, ticket);
    }
    inoutSet.Tickets.Clear();
    mReport.ReservedBytes -= inoutSet.CopiedBytes;
    --mReport.OutstandingSets;
}

void ResultReadback::remove(usize index) noexcept
{
    release(mSets[index]);
    mSets.RemoveAt(index);
}

ReadbackStatus ResultReadback::finish(Set& inoutSet, ReadbackResult& outResult) noexcept
{
    ReadbackResult result;
    result.Identity = inoutSet.Identity;
    for (usize i = 0; i < inoutSet.Fields.GetSize(); ++i)
    {
        (void)result.Values.TryAdd(0.0);
    }
    for (usize source = 0; source < inoutSet.Tickets.GetSize(); ++source)
    {
        const rhi::RasterStatus copied =
            rhi::CopyReadback(mDevice, inoutSet.Tickets[source], mScratch.GetData(), inoutSet.Bytes[source]);
        if (copied != rhi::RasterStatus::Ready)
        {
            const ReadbackStatus status = Translate(copied);
            return status == ReadbackStatus::DeviceLost ? status : ReadbackStatus::Failed;
        }
        for (usize field = 0; field < inoutSet.Fields.GetSize(); ++field)
        {
            if (inoutSet.Fields[field].Source == source)
            {
                result.Values[field] = Reduce(inoutSet.Fields[field], mScratch.GetData());
            }
        }
    }
    const uint64 now = time::Now().Nanoseconds;
    result.CopiedBytes = inoutSet.CopiedBytes;
    result.LatencyNanoseconds = now > inoutSet.StartNanoseconds ? now - inoutSet.StartNanoseconds : 0;
    result.PendingPolls = inoutSet.PendingPolls;
    outResult = Move(result);
    return ReadbackStatus::Ready;
}

ReadbackStatus ResultReadback::Poll(ReadbackResult& outResult) noexcept
{
    if (mSets.IsEmpty() == true)
    {
        return ReadbackStatus::Idle;
    }
    usize selected = mSets.GetSize();
    ReadbackStatus selectedStatus = ReadbackStatus::Pending;
    for (usize index = 0; index < mSets.GetSize(); ++index)
    {
        Set& set = mSets[index];
        ReadbackStatus status = ReadbackStatus::Ready;
        for (const rhi::ReadbackTicket& ticket : set.Tickets)
        {
            const rhi::RasterStatus polled = rhi::GetStatus(mDevice, ticket);
            if (IsTerminal(polled) == true)
            {
                status = polled == rhi::RasterStatus::DeviceLost ? ReadbackStatus::DeviceLost : ReadbackStatus::Failed;
                break;
            }
            if (polled == rhi::RasterStatus::Pending)
            {
                status = ReadbackStatus::Pending;
            }
        }
        if (status == ReadbackStatus::Pending)
        {
            ++set.PendingPolls;
            continue;
        }
        if (selected == mSets.GetSize())
        {
            selected = index;
            selectedStatus = status;
        }
    }
    if (selected == mSets.GetSize())
    {
        ++mReport.PendingPolls;
        return ReadbackStatus::Pending;
    }
    Set& set = mSets[selected];
    if (selectedStatus == ReadbackStatus::Ready)
    {
        selectedStatus = finish(set, outResult);
    }
    if (selectedStatus == ReadbackStatus::Ready)
    {
        ++mReport.DeliveredSets;
        mReport.MaxLatencyNanoseconds = outResult.LatencyNanoseconds > mReport.MaxLatencyNanoseconds
                                            ? outResult.LatencyNanoseconds
                                            : mReport.MaxLatencyNanoseconds;
    }
    else
    {
        ReadbackResult failure;
        failure.Identity = set.Identity;
        failure.PendingPolls = set.PendingPolls;
        outResult = Move(failure);
        ++mReport.FailedSets;
    }
    remove(selected);
    return selectedStatus;
}

uint32 ResultReadback::Cancel(uint64 owner, uint32 view) noexcept
{
    uint32 released = 0;
    for (usize index = mSets.GetSize(); index > 0; --index)
    {
        const ReadbackIdentity& identity = mSets[index - 1].Identity;
        if (owner != 0 && identity.Owner == owner && (view == 0 || identity.View == view))
        {
            remove(index - 1);
            ++released;
        }
    }
    mReport.CancelledSets += released;
    return released;
}

void ResultReadback::Reset() noexcept
{
    const uint32 released = static_cast<uint32>(mSets.GetSize());
    while (mSets.IsEmpty() == false)
    {
        remove(mSets.GetSize() - 1);
    }
    mReport.CancelledSets += released;
    mDevice = {};
    mIsInitialized = false;
}

ReadbackReport ResultReadback::GetReport() const noexcept
{
    return mReport;
}

ReadbackStatus ReadbackSchedule::Configure(ReadbackCadence cadence, uint32 interval) noexcept
{
    if (cadence > ReadbackCadence::EveryNRenders ||
        (cadence == ReadbackCadence::EveryNRenders &&
         (interval < MIN_READBACK_INTERVAL || interval > MAX_READBACK_INTERVAL)))
    {
        return ReadbackStatus::InvalidRequest;
    }
    *this = {};
    mCadence = cadence;
    mInterval = cadence == ReadbackCadence::EveryNRenders ? interval : 0;
    return ReadbackStatus::Ready;
}

ReadbackStatus ReadbackSchedule::Demand(bool isInFlight) noexcept
{
    if (mCadence != ReadbackCadence::OnDemand)
    {
        return ReadbackStatus::Unsupported;
    }
    if (mIsDue == true || isInFlight == true)
    {
        return ReadbackStatus::Busy;
    }
    mIsDue = true;
    return ReadbackStatus::Pending;
}

bool ReadbackSchedule::ShouldRead(const ReadbackOpportunity& opportunity) noexcept
{
    if (mCadence == ReadbackCadence::AfterAccumulation)
    {
        // Latch only when the read is issued, so an epoch completing while a set is in flight still reads once.
        if (opportunity.IsEpochComplete == false || opportunity.Epoch == 0 || opportunity.Epoch == mLatchedEpoch ||
            opportunity.IsInFlight == true)
        {
            return false;
        }
        mLatchedEpoch = opportunity.Epoch;
        return true;
    }
    if (mCadence != ReadbackCadence::OnDemand && opportunity.HasRendered == true)
    {
        bool isDue = mCadence == ReadbackCadence::EveryRender;
        if (mCadence == ReadbackCadence::EveryNRenders)
        {
            ++mRenders;
            isDue = mRenders >= mInterval;
            mRenders = isDue == true ? 0 : mRenders;
        }
        if (isDue == true)
        {
            // A newer due render replaces one still waiting for the in-flight set: coalesce to the latest.
            mSkipped += mIsDue == true ? 1 : 0;
            mIsDue = true;
        }
    }
    if (mIsDue == false || opportunity.IsInFlight == true)
    {
        return false;
    }
    mIsDue = false;
    return true;
}

uint64 ReadbackSchedule::GetSkippedReads() const noexcept
{
    return mSkipped;
}

ReadbackStatus ResolveGraphReadback(const RenderGraph& graph,
                                    const GraphReadbackSelection& selection,
                                    ReadbackSource& outSource) noexcept
{
    ReadbackSource source;
    if (selection.Kind == GraphReadbackKind::PersistentBuffer)
    {
        usize capacity = 0;
        const rhi::RasterStatus status = graph.GetPersistentBuffer(selection.Index, source.Buffer, capacity);
        if (status != rhi::RasterStatus::Ready)
        {
            return Translate(status);
        }
        usize end = 0;
        if (TryAdd(selection.Offset, selection.Size, end) == false || end > capacity)
        {
            return ReadbackStatus::InvalidRequest;
        }
        source.Kind = ReadbackSourceKind::Buffer;
        source.Offset = selection.Offset;
        source.Size = selection.Size;
    }
    else if (selection.Kind == GraphReadbackKind::Accumulation)
    {
        const rhi::RasterStatus status = graph.GetAccumulation(selection.Index, source.Buffer);
        if (status != rhi::RasterStatus::Ready)
        {
            return Translate(status);
        }
        source.Kind = ReadbackSourceKind::Buffer;
        source.Offset = selection.Offset;
        source.Size = selection.Size;
    }
    else if (selection.Kind == GraphReadbackKind::Export)
    {
        rhi::TextureAspect aspect = rhi::TextureAspect::Color;
        const rhi::RasterStatus status = graph.GetExport(selection.Index, source.Texture, aspect);
        content::render_graph_format::Resource resource{};
        if (status == rhi::RasterStatus::InvalidDescription &&
            graph.GetResourceDescription(selection.Index, resource) == true)
        {
            // A transient attachment may alias another resource by the time a copy runs.
            return ReadbackStatus::Unsupported;
        }
        if (status != rhi::RasterStatus::Ready)
        {
            return Translate(status);
        }
        if (aspect != rhi::TextureAspect::Color)
        {
            return ReadbackStatus::Unsupported;
        }
        source.Kind = ReadbackSourceKind::Texture;
        source.Region = selection.Region;
    }
    else
    {
        return ReadbackStatus::InvalidRequest;
    }
    outSource = source;
    return ReadbackStatus::Ready;
}
} // namespace ludus::graphics::renderer
