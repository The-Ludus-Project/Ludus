#pragma once
// Included only by raster.cpp. Compute packets share its physical registry,
// non-wrapping identities, immutable binding snapshots and R2 completion leases.
namespace ludus::graphics::rhi
{
namespace
{
RasterStatus ComputeAdmission(DeviceHandle device, bool mutation) noexcept
{
    const auto admission = Admission(device, mutation);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    DeviceInfo info;
    const auto state = GetDeviceInfo(device, info);
    if (state != DeviceStatus::Ready)
    {
        return state == DeviceStatus::DeviceLost ? RasterStatus::DeviceLost : RasterStatus::NotReady;
    }
    return info.Enabled.Compute ? RasterStatus::Ready : RasterStatus::Unsupported;
}
RasterStatus ValidateCompute(DeviceHandle device, const ComputeDispatch& dispatch, ComputePacket& packet) noexcept
{
    const auto admission = ComputeAdmission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const auto* pipeline = Resolve(dispatch.Pipeline, RasterKind::ComputePipeline);
    const auto* set = Resolve(dispatch.Bindings, RasterKind::Set);
    if (pipeline == nullptr || set == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    const Record* records[]{pipeline, set};
    for (const auto* record : records)
    {
        if (record->Status != RasterStatus::Ready)
        {
            return record->Status == RasterStatus::Pending ? RasterStatus::NotReady : record->Status;
        }
    }
    if (pipeline->Compute.Native.SubmitOrNull != nullptr &&
        (pipeline->Compute.NativeSet != RasterAccess::Slot(dispatch.Bindings) || dispatch.Groups[0] != 1 ||
         dispatch.Groups[1] != 1 || dispatch.Groups[2] != 1))
    {
        return RasterStatus::InvalidDescription;
    }
    if (pipeline->Compute.Layout != set->Set.Layout)
    {
        return RasterStatus::InvalidDescription;
    }
    const RasterStatus offsetsStatus = ValidateBindingOffsets(set->Set, dispatch.BindingOffsets);
    if (offsetsStatus != RasterStatus::Ready)
    {
        return offsetsStatus;
    }
    packet.BindingOffsets = dispatch.BindingOffsets;
    packet.DynamicOffsetCount = CollectDynamicOffsets(At(RasterKind::Layout, set->Set.Layout).Layout,
                                                      dispatch.BindingOffsets,
                                                      packet.DynamicOffsets);
    const auto limits = backend::ComputeLimits();
    for (usize i = 0; i < 3; ++i)
    {
        if (dispatch.Groups[i] == 0 || dispatch.Groups[i] > limits.MaxDispatch[i])
        {
            return RasterStatus::InvalidDescription;
        }
        packet.Groups[i] = dispatch.Groups[i];
    }
    // R12a: Groups above are the validated per-axis maxima the GPU-written counts must respect.
    if (RasterAccess::Owner(dispatch.Indirect) != 0)
    {
        const Record* indirect = Resolve(dispatch.Indirect, RasterKind::Buffer);
        if (indirect == nullptr)
        {
            return RasterStatus::InvalidHandle;
        }
        if (indirect->Status != RasterStatus::Ready)
        {
            return indirect->Status == RasterStatus::Pending ? RasterStatus::NotReady : indirect->Status;
        }
        if (CurrentDeviceProfile().Indirect.HasIndirectDispatch == false)
        {
            return RasterStatus::Unsupported;
        }
        if (pipeline->Compute.Native.SubmitOrNull != nullptr || indirect->Buffer.Role != BufferRole::StorageIndirect ||
            dispatch.IndirectOffset % INDIRECT_ARGUMENT_ALIGNMENT_BYTES != 0 ||
            Fits(dispatch.IndirectOffset, sizeof(DispatchIndirectArguments), indirect->Buffer.Size) == false)
        {
            return RasterStatus::InvalidDescription;
        }
        packet.Indirect = RasterAccess::Slot(dispatch.Indirect);
        packet.IndirectOffset = dispatch.IndirectOffset;
    }
    else if (dispatch.IndirectOffset != 0)
    {
        return RasterStatus::InvalidDescription;
    }
    packet.Pipeline = RasterAccess::Slot(dispatch.Pipeline);
    packet.Set = RasterAccess::Slot(dispatch.Bindings);
    return RasterStatus::Ready;
}
void ComputeReferences(const ComputePacket& packet, bool retain) noexcept
{
    if (retain)
    {
        Retain(RasterKind::ComputePipeline, packet.Pipeline);
        Retain(RasterKind::Set, packet.Set);
        if (packet.Indirect != RASTER_INVALID)
        {
            Retain(RasterKind::Buffer, packet.Indirect);
        }
    }
    else
    {
        Release(RasterKind::ComputePipeline, packet.Pipeline);
        Release(RasterKind::Set, packet.Set);
        if (packet.Indirect != RASTER_INVALID)
        {
            Release(RasterKind::Buffer, packet.Indirect);
        }
    }
}
RasterStatus ComputePacketStatus(const ComputePacket& packet) noexcept
{
    const Record* records[]{&At(RasterKind::ComputePipeline, packet.Pipeline), &At(RasterKind::Set, packet.Set)};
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
    return RasterStatus::Ready;
}
RasterStatus EncodeCompute(const ComputePacket& packet) noexcept
{
    if (At(RasterKind::ComputePipeline, packet.Pipeline).Compute.Native.SubmitOrNull != nullptr)
    {
        if (GetRasterState().NativeComputePassCount == MAX_NATIVE_COMPUTE_PASSES_PER_FRAME)
        {
            return RasterStatus::CapacityExceeded;
        }
        ++GetRasterState().NativeComputePassCount;
    }
    FrameRetain(RasterKind::ComputePipeline, packet.Pipeline);
    FrameRetain(RasterKind::Set, packet.Set);
    if (packet.Indirect != RASTER_INVALID)
    {
        FrameRetain(RasterKind::Buffer, packet.Indirect);
    }
    const auto& set = At(RasterKind::Set, packet.Set).Set;
    const RasterLayout& layout = set.Description;
    for (usize i = 0; i < layout.DescriptorCount; ++i)
    {
        const RasterBindingKind bindingKind = layout.GetDescriptorBinding(i).Kind;
        const RasterKind kind = bindingKind == RasterBindingKind::RayScene ? RasterKind::RayScene
                                : ViewBinding(bindingKind) == true         ? RasterKind::View
                                                                           : RasterKind::Buffer;
        FrameRetain(kind, set.Slots[i]);
        if (kind == RasterKind::View)
        {
            FrameRetain(RasterKind::Texture, At(RasterKind::View, set.Slots[i]).TextureSlot);
        }
        if (layout.GetDescriptorBinding(i).Kind == RasterBindingKind::StorageReadWrite)
        {
            At(RasterKind::Buffer, set.Slots[i]).FrameBufferWritten = true;
        }
    }
    return backend::ComputeEncode(packet);
}
} // namespace
RasterStatus GetComputeCapabilities(DeviceHandle device, ComputeCapabilities& output) noexcept
{
    const auto admission = ComputeAdmission(device, false);
    if (admission != RasterStatus::InvalidHandle)
    {
        output = admission == RasterStatus::Ready ? backend::ComputeLimits() : ComputeCapabilities{};
    }
    return admission;
}
RasterStatus CreateComputePipeline(DeviceHandle device,
                                   const ComputePipelineDescription& description,
                                   ComputePipelineHandle& output) noexcept
{
    const auto admission = ComputeAdmission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    GpuDebugName debugName;
    if (MakeGpuDebugName(description.DebugName, debugName) == false)
    {
        return RasterStatus::InvalidDescription;
    }
    const auto* shader = Resolve(description.Shader, RasterKind::Shader);
    const auto* layout = Resolve(description.Layout, RasterKind::Layout);
    if (shader == nullptr || layout == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    const Record* dependencies[]{shader, layout};
    for (const auto* dependency : dependencies)
    {
        if (dependency->Status != RasterStatus::Ready)
        {
            return dependency->Status == RasterStatus::Pending ? RasterStatus::NotReady : dependency->Status;
        }
    }
    if (shader->Shader.Stage != ShaderStage::Compute || ShaderFits(shader->Shader, layout->Layout) == false)
    {
        return RasterStatus::InvalidDescription;
    }
    for (usize i = 0; i < layout->Layout.Count; ++i)
    {
        if (layout->Layout.Entries[i].Visibility != RasterVisibility::Compute ||
            (BufferBinding(layout->Layout.Entries[i].Kind) == false &&
             layout->Layout.Entries[i].Kind != RasterBindingKind::RayScene &&
             layout->Layout.Entries[i].Kind != RasterBindingKind::Texture2D &&
             layout->Layout.Entries[i].Kind != RasterBindingKind::TextureDepth2D &&
             StorageTextureBinding(layout->Layout.Entries[i].Kind) == false))
        {
            return RasterStatus::InvalidDescription;
        }
    }
    return Publish(RasterKind::ComputePipeline, output, [&](usize slot, Record& record) noexcept {
        record.Compute.ShouldPrepareAsynchronously =
            description.ShouldPrepareAsynchronously == true || shader->Shader.ShouldPrepareAsynchronously == true;
        record.Compute.DebugName = description.DebugName.IsEmpty() == true ? shader->Shader.DebugName : debugName;
        record.Compute.Shader = RasterAccess::Slot(description.Shader);
        record.Compute.Layout = RasterAccess::Slot(description.Layout);
        for (usize i = 0; i < 3; ++i)
        {
            record.Compute.WorkgroupSize[i] = shader->Shader.WorkgroupSize[i];
        }
        return backend::ComputeCreatePipeline(slot, record.Compute, record.Request);
    });
}
RasterStatus CreateNativeComputePipeline(DeviceHandle device,
                                         const NativeComputePipelineDescription& description,
                                         ComputePipelineHandle& outPipeline) noexcept
{
    const RasterStatus admission = ComputeAdmission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    NativeDeviceInfo native;
    if (backend::NativeInteropSupported() == false)
    {
        return RasterStatus::Unsupported;
    }
    const RasterStatus nativeStatus = backend::NativeDeviceSnapshot(native);
    if (nativeStatus != RasterStatus::Ready)
    {
        return nativeStatus;
    }
    if (native.Identity.Api != Backend::Metal)
    {
        return RasterStatus::Unsupported;
    }
    if (description.PrepareOrNull == nullptr || description.SubmitOrNull == nullptr ||
        description.RetainOrNull == nullptr || description.ReleaseOrNull == nullptr ||
        description.DrainOrNull == nullptr)
    {
        return RasterStatus::InvalidDescription;
    }
    const Record* setOrNull = Resolve(description.Bindings, RasterKind::Set);
    if (setOrNull == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    if (setOrNull->Status != RasterStatus::Ready)
    {
        return setOrNull->Status;
    }
    const RasterLayout& layout = setOrNull->Set.Description;
    for (usize index = 0; index < layout.Count; ++index)
    {
        const RasterBinding& entry = layout.Entries[index];
        if (entry.Visibility != RasterVisibility::Compute || entry.HasDynamicOffset == true || entry.Count != 1 ||
            entry.IsRuntimeSized == true || entry.HasPartialBinding == true ||
            entry.Indexing != RasterBindingIndexing::Constant ||
            (entry.Kind != RasterBindingKind::StorageRead && entry.Kind != RasterBindingKind::StorageReadWrite))
        {
            return RasterStatus::InvalidDescription;
        }
    }
    return Publish(RasterKind::ComputePipeline, outPipeline, [&](usize slot, Record& inoutRecord) noexcept {
        inoutRecord.Compute.Layout = setOrNull->Set.Layout;
        inoutRecord.Compute.Native = description;
        inoutRecord.Compute.NativeSet = RasterAccess::Slot(description.Bindings);
        return backend::ComputeCreatePipeline(slot, inoutRecord.Compute, inoutRecord.Request);
    });
}
RasterStatus GetStatus(DeviceHandle device, ComputePipelineHandle handle) noexcept
{
    const auto admission = ComputeAdmission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    Collect();
    const auto current = ComputeAdmission(device, false);
    if (current != RasterStatus::Ready)
    {
        return current;
    }
    const auto* record = Resolve(handle, RasterKind::ComputePipeline);
    return record == nullptr ? RasterStatus::InvalidHandle : record->Status;
}
RasterStatus Destroy(DeviceHandle device, ComputePipelineHandle& handle) noexcept
{
    const auto admission = ComputeAdmission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    auto* record = Resolve(handle, RasterKind::ComputePipeline);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    record->Published = false;
    --record->References;
    handle = {};
    Collect();
    return RasterStatus::Ready;
}
} // namespace ludus::graphics::rhi
