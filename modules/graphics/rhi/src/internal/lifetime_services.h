#pragma once
// Private implementation included only by raster.cpp, sharing its one registry.
// Thanks to the Ludus RHI/GDI design review, "Identity and physical lifetime"
// (docs/architecture/rhi-gdi.md), for the separate CPU lease and GPU completion
// obligations. Four fixed slices per transfer direction are reused only after
// backend completion/mapping, never merely on logical cancellation.
namespace ludus::graphics::rhi
{
namespace internal
{
using namespace foundation;
struct LifetimeAccess final
{
    template <typename T>
    static uint64 Owner(T handle) noexcept
    {
        return handle.Owner;
    }
    template <typename T>
    static usize Slot(T handle) noexcept
    {
        return handle.Slot == 0 ? RASTER_INVALID : handle.Slot - 1;
    }
    template <typename T>
    static uint64 Generation(T handle) noexcept
    {
        return handle.Generation;
    }
    template <typename T>
    static void Set(T& handle, const RasterIdentity& identity) noexcept
    {
        handle.Owner = DeviceOwner();
        handle.Slot = static_cast<uint32>(identity.Slot + 1);
        handle.Generation = identity.Generation;
    }
    static uint64 Ordinal(SubmissionToken token) noexcept
    {
        return token.Ordinal;
    }
    static void Set(SubmissionToken& token, uint64 ordinal) noexcept
    {
        token.Owner = DeviceOwner();
        token.Ordinal = ordinal;
    }
};
} // namespace internal
namespace
{
struct LifetimeRecord
{
    uint64 Owner = 0;
    uint64 Generation = 1;
    bool Published = false;
};
struct BatchRecord final : LifetimeRecord
{
    bool Finished = false;
    usize Count = 0;
    StorageArray<RasterPacket> Packets;
};
struct TransferRecord final : LifetimeRecord
{
    RasterStatus Status = RasterStatus::Pending;
    usize Source = 0;
    usize Size = 0;
    BufferHandle Upload{};
    bool Mutable = false;
    bool CompletedMutation = false;
    RasterKind Kind = RasterKind::Buffer;
    usize Other = RASTER_INVALID;
    TextureRegion Region;
    usize RowPitch = 0;
    usize NativePitch = 0;
    usize NativeSize = 0;
};
struct PipelineLease final : LifetimeRecord
{
    usize Pipeline = 0;
    /// The request joined a native pipeline an earlier request had already queued or created.
    bool IsShared = false;
};
/// Batch, transfer and pipeline-lease records of one owner slot (R14c).
struct LifetimeState final
{
    StorageTable<BatchRecord> Batches;
    TransferRecord Uploads[LIFETIME_TRANSFERS];
    TransferRecord Readbacks[LIFETIME_TRANSFERS];
    StorageTable<PipelineLease> PipelineLeases;
    usize PeakUploadOccupiedBytes = 0;
};
StaticArray<LifetimeState, MAX_DEVICE_OWNERS> gLifetimeStates{};
/// The lifetime records of the bound owner slot.
LifetimeState& GetLifetimeState() noexcept
{
    return gLifetimeStates[GetBoundOwnerSlot()];
}
// Thanks to Aiken, Fähndrich and Levien, "Better Static Memory Management: Improving Region-Based
// Analysis of Higher-Order Languages", PLDI 1995, §1/Fig. 1, for overlapping region lifetimes.
// https://www.microsoft.com/en-us/research/wp-content/uploads/1995/06/afl-pldi95.pdf
// This ring observes runtime completion ownership instead of inferring lifetime from caller scope.
void RecordUploadHighWater() noexcept
{
    LifetimeState& state = GetLifetimeState();
    usize occupiedBytes = 0;
    for (const TransferRecord& record : state.Uploads)
    {
        if (record.Owner != 0)
        {
            occupiedBytes += CurrentStorageLimits().TransferBytes;
        }
    }
    if (occupiedBytes > state.PeakUploadOccupiedBytes)
    {
        state.PeakUploadOccupiedBytes = occupiedBytes;
    }
}
// Transfer scratch is shared by every owner: an operation fills it and the backend copies it
// into its own staging before returning to the owner thread, so no owner's bytes outlive the call.
alignas(16) uint8 gReadbackScratch[LIFETIME_TRANSFER_BYTES]{};
alignas(16) uint8 gUploadBytes[LIFETIME_TRANSFERS][LIFETIME_TRANSFER_BYTES]{};

template <typename T, typename H, usize N>
T* ResolveLifetime(T (&records)[N], H handle) noexcept
{
    const auto slot = LifetimeAccess::Slot(handle);
    if (slot >= N || LifetimeAccess::Owner(handle) == 0)
    {
        return nullptr;
    }
    auto& record = records[slot];
    return record.Published && record.Owner == DeviceOwner() && record.Owner == LifetimeAccess::Owner(handle) &&
                   record.Generation == LifetimeAccess::Generation(handle)
               ? &record
               : nullptr;
}
template <typename T, typename H>
T* ResolveLifetime(StorageTable<T>& records, H handle) noexcept
{
    const auto slot = LifetimeAccess::Slot(handle);
    if (slot >= records.GetSize() || LifetimeAccess::Owner(handle) == 0)
    {
        return nullptr;
    }
    auto& record = records[slot];
    return record.Published && record.Owner == DeviceOwner() && record.Owner == LifetimeAccess::Owner(handle) &&
                   record.Generation == LifetimeAccess::Generation(handle)
               ? &record
               : nullptr;
}
template <typename T>
RasterStatus ReserveLifetime(StorageTable<T>& records, usize& slot, usize limit) noexcept
{
    bool exhausted = false;
    for (slot = 0; slot < limit; ++slot)
    {
        if (slot == records.GetSize() && records.EnsureSlots(slot + 1) == false)
        {
            return StorageFailure();
        }
        const auto& record = records[slot];
        if (record.Owner != 0)
        {
            continue;
        }
        if (record.Generation == 0)
        {
            exhausted = true;
            continue;
        }
        return RasterStatus::Ready;
    }
    return exhausted ? RasterStatus::IdentityExhausted : RasterStatus::CapacityExceeded;
}
template <typename T>
void ResetLifetime(T& record) noexcept
{
    const auto generation = RasterNextGeneration(record.Generation);
    record = {};
    record.Generation = generation;
}
template <typename T, usize N>
RasterStatus ReserveLifetime(T (&records)[N], usize& slot, bool (*available)(usize) noexcept = nullptr) noexcept
{
    bool exhausted = false;
    for (slot = 0; slot < N; ++slot)
    {
        if (records[slot].Owner != 0)
        {
            continue;
        }
        if (records[slot].Generation == 0)
        {
            exhausted = true;
            continue;
        }
        if (slot >= CurrentStorageLimits().TransferSlices || (available != nullptr && available(slot) == false))
        {
            continue;
        }
        return RasterStatus::Ready;
    }
    return exhausted ? RasterStatus::IdentityExhausted : RasterStatus::CapacityExceeded;
}
void PacketReferences(const RasterPacket& packet, bool retain) noexcept
{
    const auto reference = [retain](RasterKind kind, usize slot) noexcept {
        if (retain)
        {
            Retain(kind, slot);
        }
        else
        {
            Release(kind, slot);
        }
    };
    reference(RasterKind::Pipeline, packet.Pipeline);
    reference(RasterKind::Set, packet.Set);
    if (packet.Indices != RASTER_INVALID)
    {
        reference(RasterKind::Buffer, packet.Indices);
    }
    if (packet.Indirect != RASTER_INVALID)
    {
        reference(RasterKind::Buffer, packet.Indirect);
    }
    for (usize i = 0; i < At(RasterKind::Pipeline, packet.Pipeline).Pipeline.StreamCount; ++i)
    {
        reference(RasterKind::Buffer, packet.Vertices[i]);
    }
}
void DropBatch(BatchRecord& record) noexcept
{
    for (usize i = 0; i < record.Count; ++i)
    {
        PacketReferences(record.Packets[i], false);
    }
    ResetLifetime(record);
}
RasterStatus PacketStatus(const RasterPacket& packet) noexcept
{
    // An R12a non-indexed packet has no index record; its set stands in for the third entry.
    const Record* records[]{&At(RasterKind::Pipeline, packet.Pipeline),
                            &At(RasterKind::Set, packet.Set),
                            packet.Indices != RASTER_INVALID ? &At(RasterKind::Buffer, packet.Indices)
                                                             : &At(RasterKind::Set, packet.Set)};
    for (const auto* record : records)
    {
        if (record->Status != RasterStatus::Ready)
        {
            return record->Status;
        }
    }
    if (packet.Indirect != RASTER_INVALID && At(RasterKind::Buffer, packet.Indirect).Status != RasterStatus::Ready)
    {
        return At(RasterKind::Buffer, packet.Indirect).Status;
    }
    for (usize i = 0; i < records[0]->Pipeline.StreamCount; ++i)
    {
        const auto status = At(RasterKind::Buffer, packet.Vertices[i]).Status;
        if (status != RasterStatus::Ready)
        {
            return status;
        }
    }
    return RasterStatus::Ready;
}
bool AreStencilFacesEqual(const RasterStencilFace& left, const RasterStencilFace& right) noexcept
{
    return left.Compare == right.Compare && left.Fail == right.Fail && left.DepthFail == right.DepthFail &&
           left.Pass == right.Pass;
}
// Thanks to JMC47 and MayImilae, “Ubershaders: A Ridiculous Solution to an Impossible Problem”
// (Dolphin Emulator, “Shader Variant Generation”), for documenting fixed-state pipeline variants.
// https://dolphin-emu.org/blog/2017/07/30/ubershaders/
// A shared Ludus request requires matching attachment and enabled stencil state as well as matching shaders.
// The creating request owns the native debug label. Aliases never change compatibility.
bool ArePipelinesEqual(const RasterPipelineInfo& left, const RasterPipelineInfo& right) noexcept
{
    if (left.Vertex != right.Vertex || left.Fragment != right.Fragment || left.Layout != right.Layout ||
        left.Depth != right.Depth || left.Blend != right.Blend || left.Target != right.Target ||
        left.DepthWrite != right.DepthWrite || left.ShouldWriteColor != right.ShouldWriteColor ||
        left.FillMode != right.FillMode || left.DepthCompare != right.DepthCompare ||
        left.ShouldUseAlphaToCoverage != right.ShouldUseAlphaToCoverage || left.StreamCount != right.StreamCount ||
        left.AttributeCount != right.AttributeCount || left.ColorCount != right.ColorCount ||
        left.SampleCount != right.SampleCount || left.Stencil != right.Stencil)
    {
        return false;
    }
    if (left.Stencil == true &&
        (left.StencilReadMask != right.StencilReadMask || left.StencilWriteMask != right.StencilWriteMask ||
         left.StencilReference != right.StencilReference ||
         AreStencilFacesEqual(left.StencilFront, right.StencilFront) == false ||
         AreStencilFacesEqual(left.StencilBack, right.StencilBack) == false))
    {
        return false;
    }
    for (usize i = 0; i < left.ColorCount; ++i)
    {
        if (left.ColorFormats[i] != right.ColorFormats[i])
        {
            return false;
        }
    }
    for (usize i = 0; i < left.StreamCount; ++i)
    {
        if (left.Streams[i].Stride != right.Streams[i].Stride ||
            left.Streams[i].PerInstance != right.Streams[i].PerInstance)
        {
            return false;
        }
    }
    for (usize i = 0; i < left.AttributeCount; ++i)
    {
        const RasterVertexAttribute& leftAttribute = left.Attributes[i];
        const RasterVertexAttribute& rightAttribute = right.Attributes[i];
        if (leftAttribute.Location != rightAttribute.Location || leftAttribute.Stream != rightAttribute.Stream ||
            leftAttribute.Offset != rightAttribute.Offset || leftAttribute.Format != rightAttribute.Format)
        {
            return false;
        }
    }
    return true;
}
void CanonicalizePipeline(RasterPipelineInfo& info) noexcept
{
    // At most eight entries: bounded field-wise insertion, no owning algorithm/cache.
    for (usize i = 1; i < info.AttributeCount; ++i)
    {
        const auto entry = info.Attributes[i];
        usize j = i;
        while (j > 0 && entry.Location < info.Attributes[j - 1].Location)
        {
            info.Attributes[j] = info.Attributes[j - 1];
            --j;
        }
        info.Attributes[j] = entry;
    }
}
void RetireTransfer(TransferRecord& record, bool readback, usize slot) noexcept
{
    backend::LifetimeReleaseTransfer(readback, slot);
    if (readback)
    {
        Release(record.Kind, record.Source);
    }
    else if (record.Mutable)
    {
        Release(record.Kind, record.Source);
        if (record.Other != RASTER_INVALID)
        {
            Release(RasterKind::Texture, record.Other);
        }
    }
    else
    {
        auto* buffer = Resolve(record.Upload, RasterKind::Buffer, false);
        if (buffer != nullptr)
        {
            buffer->Published = false;
            --buffer->References;
        }
    }
    ResetLifetime(record);
}
void PollTransfers() noexcept
{
    for (usize i = 0; i < LIFETIME_TRANSFERS; ++i)
    {
        for (usize direction = 0; direction < 2; ++direction)
        {
            const bool readback = direction != 0;
            TransferRecord& record = readback ? GetLifetimeState().Readbacks[i] : GetLifetimeState().Uploads[i];
            if (record.Owner == 0)
            {
                continue;
            }
            const auto status = backend::LifetimePollTransfer(readback, i);
            if (internal::GetStartup().State != StartupState::Ready)
            {
                return; // completion-observed loss can reset all registries.
            }
            if (status == RasterStatus::Pending)
            {
                continue;
            }
            record.Status = status;
            if (readback == false && record.Mutable && record.CompletedMutation == false)
            {
                auto& destination = At(record.Kind, record.Source);
                destination.Status = status;
                if (status == RasterStatus::Ready)
                {
                    if (record.Kind == RasterKind::Buffer)
                    {
                        ++destination.BufferRevision;
                    }
                    else
                    {
                        destination.InitializedMips |= uint32{1} << record.Region.Mip;
                        destination.ColorDefined =
                            destination.InitializedMips == ((uint32{1} << destination.Texture.MipLevels) - 1);
                        if (destination.Texture.Attachment)
                        {
                            destination.AttachmentState[SubresourceIndex(destination.Texture, record.Region.Mip, 0)] |=
                                COLOR_DEFINED;
                            destination.ColorDefined = AllDefined(destination.AttachmentState, COLOR_DEFINED);
                        }
                        destination.TextureUse = RasterTextureUse::SampledBoth;
                        ++destination.TextureRevision;
                    }
                }
                record.CompletedMutation = true;
            }
            if (readback == false && record.Mutable == false && status == RasterStatus::Ready)
            {
                const auto* buffer = Resolve(record.Upload, RasterKind::Buffer, false);
                record.Status = buffer != nullptr ? buffer->Status : RasterStatus::Failed;
                if (record.Status == RasterStatus::Pending)
                {
                    continue;
                }
            }
            if (record.Published == false)
            {
                RetireTransfer(record, readback, i);
            }
        }
    }
}
} // namespace
namespace internal
{
void ResetLifetimeRecords() noexcept
{
    GetLifetimeState().PeakUploadOccupiedBytes = 0;
    for (BatchRecord& batch : GetLifetimeState().Batches)
    {
        ResetLifetime(batch);
    }
    for (TransferRecord& record : GetLifetimeState().Uploads)
    {
        ResetLifetime(record);
    }
    for (TransferRecord& record : GetLifetimeState().Readbacks)
    {
        ResetLifetime(record);
    }
    for (PipelineLease& record : GetLifetimeState().PipelineLeases)
    {
        ResetLifetime(record);
    }
}
} // namespace internal
RasterStatus GetUploadRingUsage(DeviceHandle device, UploadRingUsage& outUsage) noexcept
{
    const RasterStatus status = Admission(device, false);
    if (status == RasterStatus::InvalidHandle)
    {
        return status;
    }
    outUsage = {};
    if (status != RasterStatus::Ready)
    {
        return status;
    }

    // Thanks to Mitchell and Sevitsky, "The Causes of Bloat, The Limits of Health", OOPSLA 2007,
    // §§2–3, for separating useful payload from structural overhead.
    // https://ftp.barfooze.de/pub/sabotage/tmp/oopsla2007-bloat.pdf
    // Each transfer reserves a fixed slice. Copy padding and unused slice capacity are distinct.
    const LifetimeState& state = GetLifetimeState();
    const StorageLimits& limits = CurrentStorageLimits();
    UploadRingUsage sample;
    sample.Owner = device;
    sample.SampleNanoseconds = time::NowTicks();
    sample.Observation = UploadRingObservation::Complete;
    sample.CapacityBytes = limits.TransferSlices * limits.TransferBytes;
    sample.PeakOccupiedBytes = state.PeakUploadOccupiedBytes;
    for (usize slot = 0; slot < limits.TransferSlices; ++slot)
    {
        const TransferRecord& record = state.Uploads[slot];
        if (record.Owner != 0)
        {
            sample.OccupiedBytes += limits.TransferBytes;
            sample.AlignmentPaddingBytes += record.NativeSize - record.Size;
            if (record.Published == true)
            {
                sample.LivePayloadBytes += record.Size;
            }
            else
            {
                sample.CancelledRetainedPayloadBytes += record.Size;
                sample.CancelledOccupiedBytes += limits.TransferBytes;
            }
        }
        else if (backend::LifetimeTransferAvailable(false, slot) == false)
        {
            sample.Observation = UploadRingObservation::Incomplete;
            sample.UnavailableBytes += limits.TransferBytes;
        }
        else if (record.Generation == 0)
        {
            sample.UnavailableBytes += limits.TransferBytes;
        }
        else
        {
            sample.ReusableBytes += limits.TransferBytes;
        }
    }
    sample.BackingScope = backend::GetUploadRingBacking(sample.BackingBytes);
    outUsage = sample;
    return RasterStatus::Ready;
}
RasterStatus GetLifetimeCapabilities(DeviceHandle device, LifetimeCapabilities& output) noexcept
{
    const auto admission = Admission(device, false);
    if (admission == RasterStatus::InvalidHandle)
    {
        return admission;
    }
    output = admission == RasterStatus::Ready ? LifetimeCapabilities{CurrentStorageLimits().Batches,
                                                                     CurrentStorageLimits().DrawsPerPlan,
                                                                     CurrentStorageLimits().TransferSlices,
                                                                     CurrentStorageLimits().TransferBytes,
                                                                     CurrentStorageLimits().ResourcesPerKind}
                                              : LifetimeCapabilities{};
    return admission;
}
RasterStatus BeginCommands(DeviceHandle device, CommandBatch& output) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    if (LifetimeAccess::Owner(output) != 0)
    {
        return RasterStatus::InvalidState;
    }
    usize slot = 0;
    const RasterStatus reservation = ReserveLifetime(GetLifetimeState().Batches, slot, CurrentStorageLimits().Batches);
    if (reservation != RasterStatus::Ready)
    {
        return reservation;
    }
    BatchRecord& record = GetLifetimeState().Batches[slot];
    record.Owner = DeviceOwner();
    record.Published = true;
    LifetimeAccess::Set(output, {DeviceOwner(), slot, record.Generation});
    return RasterStatus::Ready;
}
RasterStatus RecordDraw(DeviceHandle device, CommandBatch batch, const RasterDraw& draw) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    BatchRecord* record = ResolveLifetime(GetLifetimeState().Batches, batch);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    if (record->Finished)
    {
        return RasterStatus::InvalidState;
    }
    if (record->Count == CurrentStorageLimits().DrawsPerPlan)
    {
        return RasterStatus::CapacityExceeded;
    }
    RasterPacket packet;
    const auto valid = ValidateDraw(device, draw, packet);
    if (valid != RasterStatus::Ready)
    {
        return valid;
    }
    if (record->Packets.TryResize(record->Count + 1) == false)
    {
        return StorageFailure();
    }
    PacketReferences(packet, true);
    record->Packets[record->Count++] = packet;
    return RasterStatus::Ready;
}
RasterStatus FinishCommands(DeviceHandle device, CommandBatch batch) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    BatchRecord* record = ResolveLifetime(GetLifetimeState().Batches, batch);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    if (record->Finished)
    {
        return RasterStatus::InvalidState;
    }
    record->Finished = true;
    return RasterStatus::Ready;
}
RasterStatus DiscardCommands(DeviceHandle device, CommandBatch& batch) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    BatchRecord* record = ResolveLifetime(GetLifetimeState().Batches, batch);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    DropBatch(*record);
    batch = {};
    Collect();
    return RasterStatus::Ready;
}
RasterStatus GetStatus(DeviceHandle device, SubmissionToken completion) noexcept
{
    // Identity first, including after loss: stale tokens cannot query a new device.
    DeviceInfo info;
    if (GetDeviceInfo(device, info) == DeviceStatus::InvalidHandle || LifetimeAccess::Owner(completion) == 0 ||
        LifetimeAccess::Owner(completion) != DeviceOwner())
    {
        return RasterStatus::InvalidHandle;
    }
    const auto admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const auto ordinal = LifetimeAccess::Ordinal(completion);
    if (ordinal == 0 || ordinal < GetRasterState().FirstAcceptedSubmission ||
        ordinal > GetRasterState().LastAcceptedSubmission)
    {
        return RasterStatus::InvalidHandle;
    }
    const uint64 completed = backend::RasterCompleted();
    const auto current = Admission(device, false);
    if (current != RasterStatus::Ready)
    {
        return current;
    }
    Collect(completed);
    const auto collected = Admission(device, false);
    if (collected != RasterStatus::Ready)
    {
        return collected;
    }
    return ordinal <= completed ? RasterStatus::Ready : RasterStatus::Pending;
}
RasterStatus EndFrame(DeviceHandle device, SubmissionToken& completion) noexcept
{
    const auto admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    if (FrameOpen() == false || LifetimeAccess::Owner(completion) != 0)
    {
        return RasterStatus::InvalidState;
    }
    const auto reservation = ReserveFrameSubmission();
    if (reservation != RasterStatus::Ready)
    {
        return reservation;
    }
    const uint64 ordinal = GetRasterState().FrameSubmission;
    const auto ended = EndFrame(device);
    if (ended == DeviceStatus::Ready || ended == DeviceStatus::Skipped)
    {
        // RasterSubmit may observe spontaneous queue loss and reset the owner state.
        const auto current = Admission(device, false);
        if (current != RasterStatus::Ready)
        {
            return current;
        }
        LifetimeAccess::Set(completion, ordinal);
        return RasterStatus::Ready;
    }
    return ended == DeviceStatus::DeviceLost ? RasterStatus::DeviceLost : RasterStatus::Failed;
}
RasterStatus
SubmitCommands(DeviceHandle device, SurfaceHandle surface, CommandBatch& batch, SubmissionToken& completion) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    BatchRecord* record = ResolveLifetime(GetLifetimeState().Batches, batch);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    if (record->Finished == false || LifetimeAccess::Owner(completion) != 0)
    {
        return RasterStatus::InvalidState;
    }
    if (record->Count > CurrentDeviceProfile().Raster.DrawsPerFrame)
    {
        return RasterStatus::CapacityExceeded;
    }
    for (usize i = 0; i < record->Count; ++i)
    {
        const auto status = PacketStatus(record->Packets[i]);
        if (At(RasterKind::Pipeline, record->Packets[i].Pipeline).Pipeline.Target != RasterTarget::Surface)
        {
            return RasterStatus::InvalidDescription;
        }
        if (status != RasterStatus::Ready)
        {
            return status;
        }
        const auto compatible = ValidatePacketPass(record->Packets[i], {}, true);
        if (compatible != RasterStatus::Ready)
        {
            return compatible;
        }
    }
    if (GetRasterState().Submissions.Next == 0)
    {
        return RasterStatus::IdentityExhausted;
    }
    const auto preparedStorage = backend::RasterPrepareStorage();
    if (preparedStorage != RasterStatus::Ready)
    {
        return preparedStorage;
    }
    const auto reserve = backend::RasterReserveSubmission();
    if (reserve != RasterStatus::Ready)
    {
        return reserve;
    }
    const auto begun = BeginFrame(device, surface);
    if (begun != DeviceStatus::Ready)
    {
        backend::RasterDiscardSubmission();
        return ToRasterStatus(begun);
    }
    const auto current = Admission(device, false);
    if (current != RasterStatus::Ready)
    {
        return current;
    }
    RasterStatus encoded = RasterStatus::Ready;
    for (usize i = 0; i < record->Count; ++i)
    {
        encoded = EncodePacket(record->Packets[i]);
        if (encoded != RasterStatus::Ready)
        {
            break;
        }
    }
    const auto ended = EndFrame(device, completion);
    if (record->Owner != 0)
    {
        DropBatch(*record);
    }
    batch = {};
    Collect();
    return encoded != RasterStatus::Ready ? encoded : ended;
}
RasterStatus PollLifetime(DeviceHandle device) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    Collect();
    auto current = Admission(device);
    if (current != RasterStatus::Ready)
    {
        return current;
    }
    PollTransfers();
    current = Admission(device);
    if (current != RasterStatus::Ready)
    {
        return current;
    }
    for (usize slot = 0; slot < GetRasterState().Records[static_cast<usize>(RasterKind::Pipeline)].GetSize(); ++slot)
    {
        auto& pipeline = At(RasterKind::Pipeline, slot);
        if (pipeline.QueuedPipeline == false)
        {
            continue;
        }
        pipeline.QueuedPipeline = false;
        BeginPipelinePreparation(pipeline);
        const auto status = backend::RasterCreatePipeline(slot, pipeline.Pipeline, pipeline.Request);
        if (pipeline.Owner == 0)
        {
            break;
        }
        if (pipeline.Status == RasterStatus::Pending)
        {
            pipeline.Status = status;
        }
        FinishPipelinePreparation(pipeline, pipeline.Status);
        break;
    }
    Collect();
    return Admission(device);
}
RasterStatus
RequestPipeline(DeviceHandle device, const RasterPipelineDescription& description, PipelineRequest& output) noexcept
{
    if (LifetimeAccess::Owner(output) != 0)
    {
        return RasterStatus::InvalidState;
    }
    RasterPipelineInfo info;
    const auto valid = ValidatePipeline(device, description, info);
    if (valid != RasterStatus::Ready)
    {
        return valid;
    }
    CanonicalizePipeline(info);
    usize leaseSlot = 0;
    const RasterStatus reservation =
        ReserveLifetime(GetLifetimeState().PipelineLeases, leaseSlot, CurrentStorageLimits().ResourcesPerKind);
    if (reservation != RasterStatus::Ready)
    {
        return reservation;
    }
    usize pipelineSlot = RASTER_INVALID;
    for (usize i = 0; i < GetRasterState().Records[static_cast<usize>(RasterKind::Pipeline)].GetSize(); ++i)
    {
        const auto& record = At(RasterKind::Pipeline, i);
        if (record.Owner == DeviceOwner() && record.Published == true && record.ServiceOwned == true &&
            ArePipelinesEqual(record.Pipeline, info) == true)
        {
            pipelineSlot = i;
            Retain(RasterKind::Pipeline, i);
            break;
        }
    }
    const bool isShared = pipelineSlot != RASTER_INVALID;
    if (isShared == true)
    {
        ++GetRasterState().PipelinePreparation.SharedRequests;
    }
    else
    {
        const auto reserved = Reserve(RasterKind::Pipeline, pipelineSlot);
        if (reserved != RasterStatus::Ready)
        {
            return reserved;
        }
        auto& record = At(RasterKind::Pipeline, pipelineSlot);
        record.Pipeline = info;
        record.Published = true;
        record.ServiceOwned = true;
        record.QueuedPipeline = true;
        record.Preparation.RequestedNanoseconds = time::NowTicks();
        record.Preparation.IsRequested = true;
        Dependencies(record, RasterKind::Pipeline, true);
    }
    PipelineLease& lease = GetLifetimeState().PipelineLeases[leaseSlot];
    lease.Owner = DeviceOwner();
    lease.Published = true;
    lease.Pipeline = pipelineSlot;
    lease.IsShared = isShared;
    LifetimeAccess::Set(output, {DeviceOwner(), leaseSlot, lease.Generation});
    return At(RasterKind::Pipeline, pipelineSlot).Status == RasterStatus::Ready ? RasterStatus::Ready
                                                                                : RasterStatus::Pending;
}
RasterStatus GetStatus(DeviceHandle device, PipelineRequest request) noexcept
{
    const auto admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const PipelineLease* lease = ResolveLifetime(GetLifetimeState().PipelineLeases, request);
    if (lease == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    if (FrameOpen() == false)
    {
        const auto polled = PollLifetime(device);
        if (polled != RasterStatus::Ready)
        {
            return polled;
        }
    }
    return At(RasterKind::Pipeline, lease->Pipeline).Status;
}
RasterStatus GetRequestedPipeline(DeviceHandle device, PipelineRequest request, RasterPipelineHandle& output) noexcept
{
    if (RasterAccess::Owner(output) != 0)
    {
        return RasterStatus::InvalidState;
    }
    const auto status = GetStatus(device, request);
    if (status != RasterStatus::Ready)
    {
        // Inside a frame no creation can launch, so a still-preparing pipeline misses this draw.
        const PipelineLease* pendingLeaseOrNull = ResolveLifetime(GetLifetimeState().PipelineLeases, request);
        if (status == RasterStatus::Pending && pendingLeaseOrNull != nullptr && FrameOpen() == true)
        {
            NoteFirstUseMiss(At(RasterKind::Pipeline, pendingLeaseOrNull->Pipeline));
        }
        return status;
    }
    const PipelineLease* lease = ResolveLifetime(GetLifetimeState().PipelineLeases, request);
    if (lease == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    const auto& pipeline = At(RasterKind::Pipeline, lease->Pipeline);
    RasterAccess::Set(output, {pipeline.Owner, lease->Pipeline, pipeline.Generation});
    return RasterStatus::Ready;
}
RasterStatus Release(DeviceHandle device, PipelineRequest& request) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    PipelineLease* lease = ResolveLifetime(GetLifetimeState().PipelineLeases, request);
    if (lease == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    const auto slot = lease->Pipeline;
    ResetLifetime(*lease);
    request = {};
    bool owned = false;
    for (const PipelineLease& other : GetLifetimeState().PipelineLeases)
    {
        owned = owned || (other.Owner == DeviceOwner() && other.Published && other.Pipeline == slot);
    }
    auto& pipeline = At(RasterKind::Pipeline, slot);
    --pipeline.References;
    if (owned == false)
    {
        pipeline.Published = false;
        if (pipeline.QueuedPipeline)
        {
            pipeline.QueuedPipeline = false;
            pipeline.Status = RasterStatus::Failed;
        }
    }
    Collect();
    return RasterStatus::Ready;
}
namespace
{
/// Count owned leases sharing one native pipeline slot.
uint32 CountPipelineRequests(usize pipelineSlot) noexcept
{
    uint32 count = 0;
    for (const PipelineLease& lease : GetLifetimeState().PipelineLeases)
    {
        if (lease.Owner == DeviceOwner() && lease.Published == true && lease.Pipeline == pipelineSlot)
        {
            ++count;
        }
    }
    return count;
}
} // namespace
RasterStatus
GetPipelinePreparation(DeviceHandle device, RasterPipelineHandle pipeline, PipelinePreparation& outPreparation) noexcept
{
    const RasterStatus admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const Record* recordOrNull = Resolve(pipeline, RasterKind::Pipeline);
    if (recordOrNull == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    PipelinePreparation preparation;
    DescribePipelinePreparation(*recordOrNull, preparation);
    preparation.Requests = recordOrNull->ServiceOwned == true ? CountPipelineRequests(RasterAccess::Slot(pipeline)) : 0;
    outPreparation = preparation;
    return RasterStatus::Ready;
}
RasterStatus
GetPipelinePreparation(DeviceHandle device, PipelineRequest request, PipelinePreparation& outPreparation) noexcept
{
    const RasterStatus admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const PipelineLease* leaseOrNull = ResolveLifetime(GetLifetimeState().PipelineLeases, request);
    if (leaseOrNull == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    PipelinePreparation preparation;
    DescribePipelinePreparation(At(RasterKind::Pipeline, leaseOrNull->Pipeline), preparation);
    preparation.Requests = CountPipelineRequests(leaseOrNull->Pipeline);
    preparation.IsShared = leaseOrNull->IsShared;
    outPreparation = preparation;
    return RasterStatus::Ready;
}
RasterStatus GetPipelinePreparationReport(DeviceHandle device, PipelinePreparationReport& outReport) noexcept
{
    const RasterStatus admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    PipelinePreparationReport report;
    report.SelectedBackend = internal::GetStartup().SelectedBackend;
    for (const Record& record : GetRasterState().Records[static_cast<usize>(RasterKind::Pipeline)])
    {
        if (record.Owner != DeviceOwner())
        {
            continue;
        }
        if (record.Status == RasterStatus::Ready)
        {
            ++report.ResidentPipelines;
        }
        else if (record.Status == RasterStatus::Pending)
        {
            ++report.PreparingPipelines;
        }
    }
    report.NativeCreations = GetRasterState().PipelinePreparation.NativeCreations;
    report.SharedRequests = GetRasterState().PipelinePreparation.SharedRequests;
    report.FirstUseMisses = GetRasterState().PipelinePreparation.FirstUseMisses;
    report.FailedPreparations = GetRasterState().PipelinePreparation.FailedPreparations;
    report.PreparationSeconds =
        time::ToSeconds(time::Duration{GetRasterState().PipelinePreparation.PreparationNanoseconds});
    outReport = report;
    return RasterStatus::Ready;
}
RasterStatus RequestBufferUpload(DeviceHandle device,
                                 const BufferDescription& description,
                                 const uint8* bytes,
                                 usize byteCount,
                                 UploadTicket& output) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    if (LifetimeAccess::Owner(output) != 0)
    {
        return RasterStatus::InvalidState;
    }
    const auto alignment = description.Role == BufferRole::Index16   ? 2U
                           : description.Role == BufferRole::Uniform ? 16U
                                                                     : 4U;
    if (bytes == nullptr || byteCount == 0 || byteCount != description.Size || byteCount % alignment != 0 ||
        static_cast<uint8>(description.Role) > static_cast<uint8>(BufferRole::Uniform))
    {
        return RasterStatus::InvalidDescription;
    }
    if (byteCount > backend::RasterLimits().MaxBufferSize)
    {
        return RasterStatus::InvalidDescription;
    }
    if (byteCount > CurrentStorageLimits().TransferBytes)
    {
        return RasterStatus::CapacityExceeded;
    }
    const auto polled = PollLifetime(device);
    if (polled != RasterStatus::Ready)
    {
        return polled;
    }
    usize slot = 0;
    const RasterStatus reserved = ReserveLifetime(GetLifetimeState().Uploads, slot, [](usize candidate) noexcept {
        return backend::LifetimeTransferAvailable(false, candidate);
    });
    if (reserved != RasterStatus::Ready)
    {
        return reserved;
    }
    std::memcpy(gUploadBytes[slot], bytes, byteCount);
    constexpr usize COPY_ALIGNMENT_MASK = internal::BUFFER_ALIGNMENT_BYTES - 1;
    const usize padded = (byteCount + COPY_ALIGNMENT_MASK) & ~COPY_ALIGNMENT_MASK;
    std::memset(gUploadBytes[slot] + byteCount, 0, padded - byteCount);
    BufferHandle buffer;
    const auto created = Publish(
        RasterKind::Buffer,
        buffer,
        [&](usize bufferSlot, Record& record) noexcept {
            record.Buffer = description;
            if (description.Role == BufferRole::Index16 || description.Role == BufferRole::Index32)
            {
                if (record.Indices.TryResize(byteCount) == false)
                {
                    return StorageFailure();
                }
                std::memcpy(record.Indices.GetData(), gUploadBytes[slot], byteCount);
                // Draw validation reads these maxima (raster.cpp ComputeIndexRangeMaximum); without them
                // every indexed draw from an uploaded index buffer is rejected.
                const usize width = description.Role == BufferRole::Index16 ? 2 : 4;
                if (BuildIndexBlockMaxima(record.Indices, width, record.IndexBlockMaxima) == false)
                {
                    return StorageFailure();
                }
            }
            return backend::LifetimeUpload(slot, description, {bufferSlot, record.Request}, gUploadBytes[slot], padded);
        },
        description.Size);
    if (created != RasterStatus::Ready && created != RasterStatus::Pending)
    {
        return created;
    }
    TransferRecord& request = GetLifetimeState().Uploads[slot];
    request.Owner = DeviceOwner();
    request.Published = true;
    request.Source = RasterAccess::Slot(buffer);
    request.Size = byteCount;
    request.NativeSize = padded;
    request.Upload = buffer;
    RecordUploadHighWater();
    LifetimeAccess::Set(output, {DeviceOwner(), slot, request.Generation});
    return RasterStatus::Pending;
}
RasterStatus RequestBufferReadback(DeviceHandle device,
                                   BufferHandle source,
                                   usize offset,
                                   usize size,
                                   ReadbackTicket& output) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    if (LifetimeAccess::Owner(output) != 0)
    {
        return RasterStatus::InvalidState;
    }
    const auto* buffer = Resolve(source, RasterKind::Buffer);
    if (buffer == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    if (buffer->Status != RasterStatus::Ready)
    {
        return buffer->Status;
    }
    if (size == 0 || size % internal::BUFFER_ALIGNMENT_BYTES != 0 || offset % internal::BUFFER_ALIGNMENT_BYTES != 0 ||
        Fits(offset, size, buffer->Buffer.Size) == false)
    {
        return RasterStatus::InvalidDescription;
    }
    if (size > CurrentStorageLimits().TransferBytes)
    {
        return RasterStatus::CapacityExceeded;
    }
    const auto polled = PollLifetime(device);
    if (polled != RasterStatus::Ready)
    {
        return polled;
    }
    usize slot = 0;
    const RasterStatus reserved = ReserveLifetime(GetLifetimeState().Readbacks, slot, [](usize candidate) noexcept {
        return backend::LifetimeTransferAvailable(true, candidate);
    });
    if (reserved != RasterStatus::Ready)
    {
        return reserved;
    }
    const auto started =
        backend::LifetimeReadback(slot, buffer->Buffer.Role, {RasterAccess::Slot(source), offset, size});
    if (started != RasterStatus::Ready && started != RasterStatus::Pending)
    {
        return started;
    }
    if (internal::GetStartup().State != StartupState::Ready)
    {
        return Admission(device);
    }
    TransferRecord& request = GetLifetimeState().Readbacks[slot];
    request.Owner = DeviceOwner();
    request.Published = true;
    request.Source = RasterAccess::Slot(source);
    request.Size = size;
    request.NativeSize = size;
    Retain(RasterKind::Buffer, request.Source);
    LifetimeAccess::Set(output, {DeviceOwner(), slot, request.Generation});
    return RasterStatus::Pending;
}
RasterStatus GetStatus(DeviceHandle device, UploadTicket ticket) noexcept
{
    const auto admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    TransferRecord* record = ResolveLifetime(GetLifetimeState().Uploads, ticket);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    if (FrameOpen() == false)
    {
        const auto polled = PollLifetime(device);
        if (polled != RasterStatus::Ready)
        {
            return polled;
        }
    }
    return record->Status;
}
RasterStatus GetStatus(DeviceHandle device, ReadbackTicket ticket) noexcept
{
    const auto admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    TransferRecord* record = ResolveLifetime(GetLifetimeState().Readbacks, ticket);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    if (FrameOpen() == false)
    {
        const auto polled = PollLifetime(device);
        if (polled != RasterStatus::Ready)
        {
            return polled;
        }
    }
    return record->Status;
}
RasterStatus TakeUploadedBuffer(DeviceHandle device, UploadTicket& ticket, BufferHandle& output) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    if (RasterAccess::Owner(output) != 0)
    {
        return RasterStatus::InvalidState;
    }
    const auto status = GetStatus(device, ticket);
    if (status != RasterStatus::Ready)
    {
        return status;
    }
    TransferRecord* record = ResolveLifetime(GetLifetimeState().Uploads, ticket);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    output = record->Upload;
    backend::LifetimeReleaseTransfer(false, LifetimeAccess::Slot(ticket));
    ResetLifetime(*record);
    ticket = {};
    return RasterStatus::Ready;
}
RasterStatus CopyReadback(DeviceHandle device, ReadbackTicket ticket, uint8* output, usize capacity) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const TransferRecord* record = ResolveLifetime(GetLifetimeState().Readbacks, ticket);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    if (output == nullptr || capacity < record->Size)
    {
        return RasterStatus::InvalidDescription;
    }
    const auto status = GetStatus(device, ticket);
    if (status != RasterStatus::Ready)
    {
        return status;
    }
    const auto copied =
        backend::LifetimeCopyReadback(LifetimeAccess::Slot(ticket), gReadbackScratch, record->NativeSize);
    if (copied == RasterStatus::Ready)
    {
        const auto current = Admission(device, false);
        if (current != RasterStatus::Ready)
        {
            return current;
        }
        if (record->Kind == RasterKind::Texture)
        {
            std::memset(output, 0, record->Size);
            for (usize row = 0; row < record->Region.Height; ++row)
            {
                std::memcpy(output + row * record->RowPitch,
                            gReadbackScratch + row * record->NativePitch,
                            static_cast<usize>(record->Region.Width) * 4);
            }
        }
        else
        {
            std::memcpy(output, gReadbackScratch, record->Size);
        }
    }
    return copied;
}
RasterStatus Release(DeviceHandle device, UploadTicket& ticket) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    TransferRecord* record = ResolveLifetime(GetLifetimeState().Uploads, ticket);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    record->Published = false;
    auto* buffer = Resolve(record->Upload, RasterKind::Buffer, false);
    if (buffer != nullptr)
    {
        buffer->Published = false;
    }
    ticket = {};
    PollTransfers();
    Collect();
    return Admission(device);
}
RasterStatus Release(DeviceHandle device, ReadbackTicket& ticket) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    TransferRecord* record = ResolveLifetime(GetLifetimeState().Readbacks, ticket);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    record->Published = false;
    ticket = {};
    PollTransfers();
    Collect();
    return Admission(device);
}
} // namespace ludus::graphics::rhi
