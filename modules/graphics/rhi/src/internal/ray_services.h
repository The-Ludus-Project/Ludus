#pragma once
// Included only by raster.cpp. Ray resources use the same owner, incarnations,
// dependency graph and completion-gated collection as raster resources.
namespace ludus::graphics::rhi
{
namespace
{
/// Components in one ray geometry vertex position.
constexpr usize RAY_POSITION_COMPONENT_COUNT = 3;
constexpr usize RAY_TRIANGLE_CORNER_COUNT = 3;
constexpr usize RAY_OPACITY_WORD_SCALARS = 4;
constexpr usize RAY_TRIANGLE_UV_SCALARS = RAY_TRIANGLE_CORNER_COUNT * 2;
constexpr usize RAY_TRIANGLE_UV_PADDED_SCALARS = 8;
/// UV offsets count float4 words; alpha scalar offsets are aligned to four scalars.
/// Both stay exact in float32 through 2^24 words, or 2^26 aligned scalars.
constexpr usize MAX_RAY_OPACITY_WORDS = 1U << 24;
constexpr usize MAX_RAY_OPACITY_SCALARS = MAX_RAY_OPACITY_WORDS * RAY_OPACITY_WORD_SCALARS;
static_assert(RAY_TRIANGLE_UV_PADDED_SCALARS % RAY_OPACITY_WORD_SCALARS == 0);
static_assert(static_cast<usize>(static_cast<float32>(MAX_RAY_OPACITY_SCALARS - RAY_OPACITY_WORD_SCALARS)) ==
              MAX_RAY_OPACITY_SCALARS - RAY_OPACITY_WORD_SCALARS);
/// Ray visibility masks use the low eight bits.
constexpr uint32 MAX_RAY_INSTANCE_MASK = 255;
float32 RayScalar(const void* data, usize index) noexcept
{
    float32 value = 0;
    std::memcpy(&value, static_cast<const uint8*>(data) + index * sizeof(float32), sizeof(value));
    return value;
}
bool RayFinite(float32 value) noexcept
{
    return foundation::math::IsFinite(value);
}
bool RayPosition(float32 value) noexcept
{
    return RayFinite(value) && value >= -1000000 && value <= 1000000;
}
bool RayUnitInterval(float32 value) noexcept
{
    return RayFinite(value) && value >= 0 && value <= 1;
}
bool RayTransform(const float32* values) noexcept
{
    for (usize i = 0; i < 12; ++i)
    {
        if (RayPosition(values[i]) == false)
        {
            return false;
        }
    }
    const float64 determinant =
        float64(values[0]) * (float64(values[5]) * float64(values[10]) - float64(values[6]) * float64(values[9])) -
        float64(values[1]) * (float64(values[4]) * float64(values[10]) - float64(values[6]) * float64(values[8])) +
        float64(values[2]) * (float64(values[4]) * float64(values[9]) - float64(values[5]) * float64(values[8]));
    return determinant != 0;
}
bool RayRecord(Record& record) noexcept
{
    if (ReserveHostStorage(sizeof(RayRecordInfo)) == false)
    {
        return false;
    }
    record.AuxiliaryHostBytes = sizeof(RayRecordInfo);
    auto* allocation = new (std::nothrow) RayRecordInfo;
    if (allocation == nullptr)
    {
        StorageAllocationFailed();
    }
    record.Ray = core::UniquePtr<RayRecordInfo>(allocation);
    return static_cast<bool>(record.Ray);
}
template <typename T>
RasterStatus RayStatus(DeviceHandle device, T handle, RasterKind kind) noexcept
{
    const auto admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    Collect();
    const auto current = Admission(device, false);
    if (current != RasterStatus::Ready)
    {
        return current;
    }
    const auto* record = Resolve(handle, kind);
    return record == nullptr ? RasterStatus::InvalidHandle : record->Status;
}
template <typename T>
RasterStatus RayDetach(DeviceHandle device, T& handle, RasterKind kind) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    auto* record = Resolve(handle, kind);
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
template <typename T>
RasterStatus RayBytes(DeviceHandle device, T handle, RasterKind kind, RayAllocation& output) noexcept
{
    const auto admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const auto* record = Resolve(handle, kind);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    output = record->Ray->Allocation;
    return RasterStatus::Ready;
}
/// R16b: source slot of a creation that builds rather than refits or compacts.
constexpr usize RAY_NO_SOURCE = ~usize{0};
/// R16b: resolve a published refit/compaction source that has finished building.
template <typename T>
RasterStatus ResolveReadyRaySource(T handle, RasterKind kind, usize& outSlot) noexcept
{
    Collect();
    const Record* recordOrNull = Resolve(handle, kind);
    if (recordOrNull == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    if (recordOrNull->Status == RasterStatus::Pending)
    {
        return RasterStatus::NotReady;
    }
    if (recordOrNull->Status != RasterStatus::Ready)
    {
        return RasterStatus::Failed;
    }
    outSlot = RasterAccess::Slot(handle);
    return RasterStatus::Ready;
}
/// R16b: a geometry refit keeps the vertex count, index values, opaque prefix and build options.
bool IsRayGeometryTopologyEqual(const RayRecordInfo& source, const RayGeometryDescription& description) noexcept
{
    if (source.VertexCount != description.VertexCount || source.Indices.GetSize() != description.IndexCount ||
        source.OpaqueTriangleCount != description.OpaqueTriangleCount ||
        source.IsUpdatable != description.ShouldAllowUpdate ||
        source.IsCompactable != description.ShouldAllowCompaction)
    {
        return false;
    }
    for (usize i = 0; i < description.IndexCount; ++i)
    {
        if (source.Indices[i] != description.Indices[i])
        {
            return false;
        }
    }
    return true;
}
/// R16b: a scene refit keeps the instance count, each instance's exact geometry incarnation,
/// its native opacity flag and the build options; transforms, masks and opacity tables may change.
bool IsRaySceneTopologyEqual(const RayRecordInfo& source,
                             const NativeRayInstance* instances,
                             usize count,
                             bool shouldAllowUpdate) noexcept
{
    if (source.Count != count || source.IsUpdatable != shouldAllowUpdate || source.IsInstanceOpaque.GetSize() != count)
    {
        return false;
    }
    for (usize i = 0; i < count; ++i)
    {
        if (source.GeometrySlots[i] != instances[i].Geometry || source.IsInstanceOpaque[i] != instances[i].IsOpaque)
        {
            return false;
        }
    }
    return true;
}
bool ValidRay(const RayInput& ray) noexcept
{
    float64 lengthSquared = 0;
    for (usize axis = 0; axis < 3; ++axis)
    {
        if (RayPosition(ray.Origin[axis]) == false || RayFinite(ray.Direction[axis]) == false)
        {
            return false;
        }
        lengthSquared += float64(ray.Direction[axis]) * float64(ray.Direction[axis]);
    }
    return lengthSquared >= 0.99999 && lengthSquared <= 1.00001 && RayFinite(ray.MinDistance) &&
           RayFinite(ray.MaxDistance) && ray.MinDistance >= 0 && ray.MaxDistance >= ray.MinDistance && ray.Mask > 0 &&
           ray.Mask <= MAX_RAY_INSTANCE_MASK && ray.VisibilityOnly <= 1 &&
           (ray.ExcludedInstancePlusOne != 0 || ray.ExcludedPrimitive == 0);
}
} // namespace
RasterStatus GetRayCapabilities(DeviceHandle device, RayCapabilities& output) noexcept
{
    const auto admission = Admission(device, false);
    if (admission == RasterStatus::InvalidHandle)
    {
        return admission;
    }
    output = {};
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    output = backend::RayLimits();
    return output.StaticTriangles && output.InlineQueries ? RasterStatus::Ready : RasterStatus::Unsupported;
}
RasterStatus
CreateRayQueryProgram(DeviceHandle device, const ShaderDescription& description, RayQueryProgram& output) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    GpuDebugName debugName;
    if (MakeGpuDebugName(description.DebugName, debugName) == false)
    {
        return RasterStatus::InvalidDescription;
    }
    if (backend::RayLimits().InlineQueries == false)
    {
        return RasterStatus::Unsupported;
    }
    if (description.Stage != ShaderStage::Compute || description.Spirv.IsValid() == false ||
        description.Dxil.IsValid() == false)
    {
        return RasterStatus::InvalidDescription;
    }
    const RasterStatus features = internal::CheckShaderFeatures(description, internal::GetStartup());
    if (features != RasterStatus::Ready)
    {
        return features;
    }
    return Publish(RasterKind::RayProgram, output, [&description, &debugName](usize slot, Record&) noexcept {
        return backend::RayCreateProgram(slot, description, debugName);
    });
}
namespace
{
/// Build geometry, or refit the Ready update-enabled source slot when it is not RAY_NO_SOURCE.
RasterStatus BuildRayGeometry(DeviceHandle device,
                              const RayGeometryDescription& description,
                              usize source,
                              RayGeometryHandle& outGeometry) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const auto limits = backend::RayLimits();
    if (limits.StaticTriangles == false)
    {
        return RasterStatus::Unsupported;
    }
    if ((description.ShouldAllowUpdate == true && limits.Updates == false) ||
        (description.ShouldAllowCompaction == true && limits.CanCompact == false))
    {
        return RasterStatus::Unsupported;
    }
    const auto& d = description;
    if (d.Positions == nullptr || d.Indices == nullptr || d.VertexCount == 0 || d.IndexCount == 0 ||
        d.IndexCount % RAY_TRIANGLE_CORNER_COUNT != 0 ||
        d.OpaqueTriangleCount > d.IndexCount / RAY_TRIANGLE_CORNER_COUNT ||
        d.VertexCount > limits.MaxBufferBytes / (RAY_POSITION_COMPONENT_COUNT * sizeof(float32)) ||
        d.IndexCount > limits.MaxBufferBytes / (2 * sizeof(float32)) || d.ByteBudget == 0)
    {
        return RasterStatus::InvalidDescription;
    }
    for (usize i = 0; i < d.VertexCount; ++i)
    {
        for (usize axis = 0; axis < RAY_POSITION_COMPONENT_COUNT; ++axis)
        {
            if (RayPosition(RayScalar(d.Positions, i * RAY_POSITION_COMPONENT_COUNT + axis)) == false)
            {
                return RasterStatus::InvalidDescription;
            }
        }
        if (d.Texcoords != nullptr && (RayPosition(RayScalar(d.Texcoords, i * 2)) == false ||
                                       RayPosition(RayScalar(d.Texcoords, i * 2 + 1)) == false))
        {
            return RasterStatus::InvalidDescription;
        }
    }
    for (usize i = 0; i < d.IndexCount; i += 3)
    {
        for (usize corner = 0; corner < 3; ++corner)
        {
            if (d.Indices[i + corner] >= d.VertexCount)
            {
                return RasterStatus::InvalidDescription;
            }
        }
        float64 e1[3]{}, e2[3]{};
        for (usize axis = 0; axis < 3; ++axis)
        {
            const auto base = float64(RayScalar(d.Positions, usize(d.Indices[i]) * 3 + axis));
            e1[axis] = float64(RayScalar(d.Positions, usize(d.Indices[i + 1]) * 3 + axis)) - base;
            e2[axis] = float64(RayScalar(d.Positions, usize(d.Indices[i + 2]) * 3 + axis)) - base;
        }
        const float64 cross[3]{e1[1] * e2[2] - e1[2] * e2[1],
                               e1[2] * e2[0] - e1[0] * e2[2],
                               e1[0] * e2[1] - e1[1] * e2[0]};
        if (cross[0] == 0 && cross[1] == 0 && cross[2] == 0)
        {
            return RasterStatus::InvalidDescription;
        }
    }
    if (source != RAY_NO_SOURCE && IsRayGeometryTopologyEqual(*At(RasterKind::RayGeometry, source).Ray, d) == false)
    {
        return RasterStatus::InvalidDescription;
    }
    return Publish(RasterKind::RayGeometry, outGeometry, [&d, source](usize slot, Record& inoutRecord) noexcept {
        Record& record = inoutRecord;
        if (RayRecord(record) == false || record.Ray->TriangleUvs.TryResize(d.IndexCount * 2) == false)
        {
            return StorageFailure();
        }
        record.Ray->Count = d.IndexCount / RAY_TRIANGLE_CORNER_COUNT;
        record.Ray->OpaqueTriangleCount = d.OpaqueTriangleCount;
        auto& uv = record.Ray->TriangleUvs;
        for (usize i = 0; i < d.IndexCount; ++i)
        {
            uv[i * 2] = d.Texcoords == nullptr ? 0 : RayScalar(d.Texcoords, usize(d.Indices[i]) * 2);
            uv[i * 2 + 1] = d.Texcoords == nullptr ? 0 : RayScalar(d.Texcoords, usize(d.Indices[i]) * 2 + 1);
        }
        record.Ray->VertexCount = d.VertexCount;
        record.Ray->IsUpdatable = d.ShouldAllowUpdate;
        record.Ray->IsCompactable = d.ShouldAllowCompaction;
        if (d.ShouldAllowUpdate == true)
        {
            if (record.Ray->Indices.TryResize(d.IndexCount) == false)
            {
                return StorageFailure();
            }
            std::memcpy(record.Ray->Indices.GetData(), d.Indices, d.IndexCount * sizeof(uint32));
        }
        if (source == RAY_NO_SOURCE)
        {
            return backend::RayCreateGeometry(slot, d, record.Ray->Allocation);
        }
        record.Ray->Source = source;
        record.Ray->HasSource = true;
        return backend::RayUpdateGeometry(slot, source, d, record.Ray->Allocation);
    });
}
} // namespace
RasterStatus
CreateRayGeometry(DeviceHandle device, const RayGeometryDescription& description, RayGeometryHandle& output) noexcept
{
    return BuildRayGeometry(device, description, RAY_NO_SOURCE, output);
}
RasterStatus CreateProceduralRayGeometry(DeviceHandle device,
                                         const RayProceduralGeometryDescription& description,
                                         RayGeometryHandle& outGeometry) noexcept
{
    const RasterStatus admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const RayCapabilities limits = backend::RayLimits();
    if (limits.ProceduralIntersections == false)
    {
        return RasterStatus::Unsupported;
    }
    const BorrowedView<const RayProceduralBounds> bounds = description.Bounds;
    if (bounds.IsValid() == false || bounds.IsEmpty() == true || description.ByteBudget == 0)
    {
        return RasterStatus::InvalidDescription;
    }
    if (bounds.GetSize() > limits.MaxProceduralBounds ||
        bounds.GetSize() > limits.MaxBufferBytes / sizeof(RayProceduralBounds) ||
        bounds.GetSize() > description.ByteBudget / sizeof(RayProceduralBounds))
    {
        return RasterStatus::CapacityExceeded;
    }
    for (const RayProceduralBounds& box : bounds)
    {
        for (usize axis = 0; axis < RAY_POSITION_COMPONENT_COUNT; ++axis)
        {
            if (RayPosition(box.MinimumGeometry[axis]) == false || RayPosition(box.MaximumGeometry[axis]) == false ||
                box.MinimumGeometry[axis] >= box.MaximumGeometry[axis])
            {
                return RasterStatus::InvalidDescription;
            }
        }
    }
    return Publish(RasterKind::RayGeometry, outGeometry, [&description](usize slot, Record& inoutRecord) noexcept {
        if (RayRecord(inoutRecord) == false)
        {
            return StorageFailure();
        }
        inoutRecord.Ray->Profile = RaySceneProfile::Procedural;
        return backend::RayCreateProceduralGeometry(slot, description, inoutRecord.Ray->Allocation);
    });
}
RasterStatus CreateMotionRayGeometry(DeviceHandle device,
                                     const RayMotionGeometryDescription& description,
                                     RayGeometryHandle& outGeometry) noexcept
{
    const RasterStatus admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const RayCapabilities limits = backend::RayLimits();
    if (limits.Motion == false)
    {
        return RasterStatus::Unsupported;
    }
    const BorrowedView<const float32> positions = description.KeyframePositions;
    const BorrowedView<const uint32> indices = description.Indices;
    if (positions.IsValid() == false || indices.IsValid() == false || description.KeyframeCount < 2 ||
        description.VertexCount == 0 || indices.IsEmpty() == true ||
        indices.GetSize() % RAY_TRIANGLE_CORNER_COUNT != 0 || description.ByteBudget == 0)
    {
        return RasterStatus::InvalidDescription;
    }
    if (description.KeyframeCount > limits.MaxMotionKeyframes ||
        description.VertexCount >
            limits.MaxBufferBytes / sizeof(float32) / RAY_POSITION_COMPONENT_COUNT / description.KeyframeCount ||
        indices.GetSize() > limits.MaxBufferBytes / sizeof(uint32))
    {
        return RasterStatus::CapacityExceeded;
    }
    if (positions.GetSize() != description.KeyframeCount * description.VertexCount * RAY_POSITION_COMPONENT_COUNT)
    {
        return RasterStatus::InvalidDescription;
    }
    const usize positionBytes = positions.GetSize() * sizeof(float32);
    if (positionBytes > description.ByteBudget ||
        indices.GetSize() > (description.ByteBudget - positionBytes) / sizeof(uint32))
    {
        return RasterStatus::CapacityExceeded;
    }
    for (float32 coordinateGeometry : positions)
    {
        if (RayPosition(coordinateGeometry) == false)
        {
            return RasterStatus::InvalidDescription;
        }
    }
    for (uint32 index : indices)
    {
        if (index >= description.VertexCount)
        {
            return RasterStatus::InvalidDescription;
        }
    }
    return Publish(RasterKind::RayGeometry, outGeometry, [&description](usize slot, Record& inoutRecord) noexcept {
        if (RayRecord(inoutRecord) == false)
        {
            return StorageFailure();
        }
        inoutRecord.Ray->Profile = RaySceneProfile::TriangleMotion;
        return backend::RayCreateMotionGeometry(slot, description, inoutRecord.Ray->Allocation);
    });
}
RasterStatus UpdateRayGeometry(DeviceHandle device,
                               RayGeometryHandle source,
                               const RayGeometryDescription& description,
                               RayGeometryHandle& outGeometry) noexcept
{
    const RasterStatus admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    if (backend::RayLimits().Updates == false)
    {
        return RasterStatus::Unsupported;
    }
    usize slot = 0;
    const RasterStatus resolved = ResolveReadyRaySource(source, RasterKind::RayGeometry, slot);
    if (resolved != RasterStatus::Ready)
    {
        return resolved;
    }
    if (At(RasterKind::RayGeometry, slot).Ray->IsUpdatable == false)
    {
        return RasterStatus::InvalidState;
    }
    return BuildRayGeometry(device, description, slot, outGeometry);
}
RasterStatus CompactRayGeometry(DeviceHandle device,
                                const RayCompactionDescription& description,
                                RayGeometryHandle& outGeometry) noexcept
{
    const RasterStatus admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    if (backend::RayLimits().CanCompact == false)
    {
        return RasterStatus::Unsupported;
    }
    if (description.ByteBudget == 0)
    {
        return RasterStatus::InvalidDescription;
    }
    usize source = 0;
    const RasterStatus resolved = ResolveReadyRaySource(description.Source, RasterKind::RayGeometry, source);
    if (resolved != RasterStatus::Ready)
    {
        return resolved;
    }
    if (At(RasterKind::RayGeometry, source).Ray->IsCompactable == false)
    {
        return RasterStatus::InvalidState;
    }
    const usize byteBudget = description.ByteBudget;
    return Publish(RasterKind::RayGeometry,
                   outGeometry,
                   [source, byteBudget](usize slot, Record& inoutRecord) noexcept {
                       if (RayRecord(inoutRecord) == false)
                       {
                           return StorageFailure();
                       }
                       // The paged record table keeps the source address stable across the reservation.
                       const RayRecordInfo& from = *At(RasterKind::RayGeometry, source).Ray;
                       if (inoutRecord.Ray->TriangleUvs.TryResize(from.TriangleUvs.GetSize()) == false)
                       {
                           return StorageFailure();
                       }
                       for (usize i = 0; i < from.TriangleUvs.GetSize(); ++i)
                       {
                           inoutRecord.Ray->TriangleUvs[i] = from.TriangleUvs[i];
                       }
                       inoutRecord.Ray->Count = from.Count;
                       inoutRecord.Ray->OpaqueTriangleCount = from.OpaqueTriangleCount;
                       inoutRecord.Ray->VertexCount = from.VertexCount;
                       inoutRecord.Ray->Source = source;
                       inoutRecord.Ray->HasSource = true;
                       const internal::NativeRayCompaction compaction{ .Source = source, .ByteBudget = byteBudget };
                       return backend::RayCompactGeometry(slot, compaction, inoutRecord.Ray->Allocation);
                   });
}
namespace
{
/// Build a scene, or refit the Ready update-enabled source slot when it is not RAY_NO_SOURCE.
RasterStatus BuildRayScene(DeviceHandle device,
                           const RaySceneDescription& description,
                           usize source,
                           RaySceneHandle& outScene) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const RayCapabilities limits = backend::RayLimits();
    if (description.Profile > RaySceneProfile::TriangleMotion)
    {
        return RasterStatus::InvalidDescription;
    }
    if (IsRaySceneProfileSupported(description.Profile, limits) == false ||
        (description.ShouldAllowUpdate == true && limits.Updates == false))
    {
        return RasterStatus::Unsupported;
    }
    const bool isExtended = description.Profile != RaySceneProfile::StaticTriangles;
    if ((description.Instances == nullptr && description.Count != 0) || description.Count > limits.MaxInstances ||
        description.ByteBudget == 0 || (isExtended == true && description.ShouldAllowUpdate == true))
    {
        return RasterStatus::InvalidDescription;
    }
    Collect();
    StorageArray<NativeRayInstance> instances;
    StorageArray<float32> opacity;
    const usize availableScalars =
        (description.ByteBudget < limits.MaxBufferBytes ? description.ByteBudget : limits.MaxBufferBytes) /
        sizeof(float32);
    const usize maxScalars = availableScalars < MAX_RAY_OPACITY_SCALARS ? availableScalars : MAX_RAY_OPACITY_SCALARS;
    constexpr usize EMPTY_SCENE_OPACITY_SCALARS = 4;
    constexpr usize INSTANCE_OPACITY_SCALARS = 12;
    static_assert(EMPTY_SCENE_OPACITY_SCALARS % RAY_OPACITY_WORD_SCALARS == 0);
    static_assert(INSTANCE_OPACITY_SCALARS % RAY_OPACITY_WORD_SCALARS == 0);
    const usize opacityScalars = isExtended == true || description.Count == 0
                                     ? EMPTY_SCENE_OPACITY_SCALARS
                                     : description.Count * INSTANCE_OPACITY_SCALARS;
    if (opacityScalars > maxScalars)
    {
        return RasterStatus::CapacityExceeded;
    }
    if (instances.TryResize(description.Count) == false || opacity.TryResize(opacityScalars) == false)
    {
        return StorageFailure();
    }
    StorageArray<usize> uvOffsets;
    if (isExtended == false &&
        uvOffsets.TryResize(GetRasterState().Records[static_cast<usize>(RasterKind::RayGeometry)].GetSize()) == false)
    {
        return StorageFailure();
    }
    for (usize i = 0; i < description.Count; ++i)
    {
        const auto& input = description.Instances[i];
        auto* geometry = Resolve(input.Geometry, RasterKind::RayGeometry);
        if (geometry == nullptr)
        {
            return RasterStatus::InvalidHandle;
        }
        if (geometry->Status != RasterStatus::Ready)
        {
            return geometry->Status == RasterStatus::Pending ? RasterStatus::NotReady : geometry->Status;
        }
        const RaySceneProfile geometryProfile = geometry->Ray->Profile;
        const bool isStaticInExtended = isExtended == true && geometryProfile == RaySceneProfile::StaticTriangles;
        if ((geometryProfile != description.Profile && isStaticInExtended == false) ||
            (isExtended == true &&
             (input.AlphaMasked == true || input.Alpha != nullptr || geometry->Ray->OpaqueTriangleCount != 0)))
        {
            return RasterStatus::InvalidDescription;
        }
        if (RayTransform(input.Transform) == false || input.Mask == 0 || input.Mask > MAX_RAY_INSTANCE_MASK ||
            RayUnitInterval(input.Opacity) == false || RayUnitInterval(input.AlphaCutoff) == false)
        {
            return RasterStatus::InvalidDescription;
        }
        for (auto value : input.UvTransform)
        {
            if (RayPosition(value) == false)
            {
                return RasterStatus::InvalidDescription;
            }
        }
        if ((input.Alpha == nullptr) != (input.Width == 0 && input.Height == 0) ||
            (input.Alpha != nullptr &&
             (input.Width == 0 || input.Height == 0 || input.Width > 16384 || input.Height > 16384)))
        {
            return RasterStatus::InvalidDescription;
        }
        auto& native = instances[i];
        native.Geometry = RasterAccess::Slot(input.Geometry);
        native.Mask = input.Mask;
        native.IsOpaque = input.AlphaMasked == false && geometryProfile != RaySceneProfile::Procedural;
        for (usize component = 0; component < 12; ++component)
        {
            native.Transform[component] = input.Transform[component];
        }
        if (isExtended == true)
        {
            continue;
        }
        if (uvOffsets[native.Geometry] == 0)
        {
            const auto& uv = geometry->Ray->TriangleUvs;
            const usize appended = geometry->Ray->Count * RAY_TRIANGLE_UV_PADDED_SCALARS + RAY_OPACITY_WORD_SCALARS;
            const auto begin = opacity.GetSize();
            if (appended > maxScalars - begin)
            {
                return RasterStatus::CapacityExceeded;
            }
            if (opacity.TryResize(begin + appended) == false)
            {
                return StorageFailure();
            }
            // The UV pointer remains valid for existing query shaders. The preceding
            // float4 carries geometry-range identity for the matching partition-aware shader.
            std::memcpy(&opacity[begin], &geometry->Ray->OpaqueTriangleCount, sizeof(uint32));
            uvOffsets[native.Geometry] = begin / RAY_OPACITY_WORD_SCALARS + 1;
            for (usize triangle = 0; triangle < geometry->Ray->Count; ++triangle)
            {
                for (usize component = 0; component < RAY_TRIANGLE_UV_SCALARS; ++component)
                {
                    opacity[begin + RAY_OPACITY_WORD_SCALARS + triangle * RAY_TRIANGLE_UV_PADDED_SCALARS + component] =
                        uv[triangle * RAY_TRIANGLE_UV_SCALARS + component];
                }
            }
        }
        const auto alphaOffset = opacity.GetSize();
        const usize texels = usize(input.Width) * input.Height;
        const usize padded = (texels + 3) / 4 * 4;
        if (padded > maxScalars - alphaOffset)
        {
            return RasterStatus::CapacityExceeded;
        }
        if (opacity.TryResize(alphaOffset + padded) == false)
        {
            return StorageFailure();
        }
        for (usize texel = 0; texel < texels; ++texel)
        {
            if (RayUnitInterval(input.Alpha[texel]) == false)
            {
                return RasterStatus::InvalidDescription;
            }
            opacity[alphaOffset + texel] = input.Alpha[texel];
        }
        const auto base = i * 12;
        opacity[base] = static_cast<float32>(uvOffsets[native.Geometry]);
        opacity[base + 1] = static_cast<float32>(alphaOffset);
        opacity[base + 2] = static_cast<float32>(input.Width);
        opacity[base + 3] = static_cast<float32>(input.Height);
        for (usize component = 0; component < 4; ++component)
        {
            opacity[base + 4 + component] = input.UvTransform[component];
        }
        opacity[base + 8] = input.Opacity;
        opacity[base + 9] = input.AlphaCutoff;
        constexpr usize INSTANCE_ALPHA_MASK_OFFSET = 10;
        opacity[base + INSTANCE_ALPHA_MASK_OFFSET] = input.AlphaMasked == true ? 1.0f : 0.0f;
        opacity[base + 11] = static_cast<float32>((input.RepeatU ? 1U : 0U) | (input.RepeatV ? 2U : 0U) |
                                                  (input.LinearFilter ? 4U : 0U));
    }
    if (source != RAY_NO_SOURCE && IsRaySceneTopologyEqual(*At(RasterKind::RayScene, source).Ray,
                                                           instances.GetData(),
                                                           instances.GetSize(),
                                                           description.ShouldAllowUpdate) == false)
    {
        return RasterStatus::InvalidDescription;
    }
    return Publish(RasterKind::RayScene,
                   outScene,
                   [&description, &instances, &opacity, source](usize slot, Record& inoutRecord) noexcept {
                       Record& record = inoutRecord;
                       if (RayRecord(record) == false ||
                           record.Ray->GeometrySlots.TryResize(description.Count) == false)
                       {
                           return StorageFailure();
                       }
                       record.Ray->Profile = description.Profile;
                       record.Ray->Count = description.Count;
                       for (usize i = 0; i < description.Count; ++i)
                       {
                           record.Ray->GeometrySlots[i] = instances[i].Geometry;
                       }
                       record.Ray->IsUpdatable = description.ShouldAllowUpdate;
                       if (description.ShouldAllowUpdate == true)
                       {
                           if (record.Ray->IsInstanceOpaque.TryResize(description.Count) == false)
                           {
                               return StorageFailure();
                           }
                           for (usize i = 0; i < description.Count; ++i)
                           {
                               record.Ray->IsInstanceOpaque[i] = instances[i].IsOpaque;
                           }
                       }
                       const internal::NativeRaySceneDescription native
                       {
                           .Instances = instances.GetData(),
                           .Count = instances.GetSize(),
                           .Opacity = opacity.GetData(),
                           .ScalarCount = opacity.GetSize(),
                           .ByteBudget = description.ByteBudget,
                           .ShouldAllowUpdate = description.ShouldAllowUpdate,
                       };
                       if (source == RAY_NO_SOURCE)
                       {
                           return backend::RayCreateScene(slot, native, record.Ray->Allocation);
                       }
                       record.Ray->Source = source;
                       record.Ray->HasSource = true;
                       return backend::RayUpdateScene(slot, source, native, record.Ray->Allocation);
                   });
}
} // namespace
RasterStatus
CreateRayScene(DeviceHandle device, const RaySceneDescription& description, RaySceneHandle& output) noexcept
{
    return BuildRayScene(device, description, RAY_NO_SOURCE, output);
}
RasterStatus UpdateRayScene(DeviceHandle device,
                            RaySceneHandle source,
                            const RaySceneDescription& description,
                            RaySceneHandle& outScene) noexcept
{
    const RasterStatus admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    if (backend::RayLimits().Updates == false)
    {
        return RasterStatus::Unsupported;
    }
    usize slot = 0;
    const RasterStatus resolved = ResolveReadyRaySource(source, RasterKind::RayScene, slot);
    if (resolved != RasterStatus::Ready)
    {
        return resolved;
    }
    if (At(RasterKind::RayScene, slot).Ray->IsUpdatable == false)
    {
        return RasterStatus::InvalidState;
    }
    return BuildRayScene(device, description, slot, outScene);
}
RasterStatus SubmitRayQueries(DeviceHandle device,
                              RayQueryProgram program,
                              RaySceneHandle scene,
                              const RayInput* rays,
                              usize count,
                              RayQueryBatch& output) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const auto limits = backend::RayLimits();
    if (limits.InlineQueries == false)
    {
        return RasterStatus::Unsupported;
    }
    if (rays == nullptr || count == 0 || count > limits.MaxRays)
    {
        return RasterStatus::InvalidDescription;
    }
    Collect();
    auto* p = Resolve(program, RasterKind::RayProgram);
    auto* s = Resolve(scene, RasterKind::RayScene);
    if (p == nullptr || s == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    if (s->Ray->Profile != RaySceneProfile::StaticTriangles)
    {
        return RasterStatus::InvalidDescription;
    }
    if (p->Status != RasterStatus::Ready || s->Status != RasterStatus::Ready)
    {
        return p->Status == RasterStatus::Pending || s->Status == RasterStatus::Pending ? RasterStatus::NotReady
                                                                                        : RasterStatus::Failed;
    }
    for (usize i = 0; i < count; ++i)
    {
        const RayInput& ray = rays[i];
        if (ValidRay(ray) == false || ray.ExcludedInstancePlusOne > s->Ray->Count)
        {
            return RasterStatus::InvalidDescription;
        }
        if (ray.ExcludedInstancePlusOne != 0)
        {
            const usize slot = s->Ray->GeometrySlots[ray.ExcludedInstancePlusOne - 1];
            if (ray.ExcludedPrimitive >= At(RasterKind::RayGeometry, slot).Ray->Count)
            {
                return RasterStatus::InvalidDescription;
            }
        }
    }
    return Publish(RasterKind::RayBatch, output, [&rays, count, program, scene](usize slot, Record& record) noexcept {
        if (RayRecord(record) == false)
        {
            return StorageFailure();
        }
        record.Ray->Scene = RasterAccess::Slot(scene);
        record.Ray->Program = RasterAccess::Slot(program);
        record.Ray->Count = count;
        const internal::NativeRaySubmission submission
        {
            .Program = record.Ray->Program,
            .Scene = record.Ray->Scene,
            .Rays = rays,
            .Count = count,
        };
        return backend::RaySubmit(slot, submission, record.Ray->Allocation);
    });
}
RasterStatus ReadRayResults(DeviceHandle device, RayQueryBatch batch, RayResult* output, usize count) noexcept
{
    const auto status = RayStatus(device, batch, RasterKind::RayBatch);
    if (status != RasterStatus::Ready)
    {
        return status == RasterStatus::Pending ? RasterStatus::NotReady : status;
    }
    const auto* record = Resolve(batch, RasterKind::RayBatch);
    if (output == nullptr || count != record->Ray->Count)
    {
        return RasterStatus::InvalidDescription;
    }
    return backend::RayRead(RasterAccess::Slot(batch), output, count);
}
RasterStatus GetStatus(DeviceHandle d, RayGeometryHandle h) noexcept
{
    return RayStatus(d, h, RasterKind::RayGeometry);
}
RasterStatus GetStatus(DeviceHandle d, RaySceneHandle h) noexcept
{
    return RayStatus(d, h, RasterKind::RayScene);
}
RasterStatus GetStatus(DeviceHandle d, RayQueryProgram h) noexcept
{
    return RayStatus(d, h, RasterKind::RayProgram);
}
RasterStatus GetStatus(DeviceHandle d, RayQueryBatch h) noexcept
{
    return RayStatus(d, h, RasterKind::RayBatch);
}
RasterStatus Destroy(DeviceHandle d, RayGeometryHandle& h) noexcept
{
    return RayDetach(d, h, RasterKind::RayGeometry);
}
RasterStatus Destroy(DeviceHandle d, RaySceneHandle& h) noexcept
{
    return RayDetach(d, h, RasterKind::RayScene);
}
RasterStatus Destroy(DeviceHandle d, RayQueryProgram& h) noexcept
{
    return RayDetach(d, h, RasterKind::RayProgram);
}
RasterStatus Destroy(DeviceHandle d, RayQueryBatch& h) noexcept
{
    return RayDetach(d, h, RasterKind::RayBatch);
}
RasterStatus GetRayAllocation(DeviceHandle d, RayGeometryHandle h, RayAllocation& o) noexcept
{
    return RayBytes(d, h, RasterKind::RayGeometry, o);
}
RasterStatus GetRayAllocation(DeviceHandle d, RaySceneHandle h, RayAllocation& o) noexcept
{
    return RayBytes(d, h, RasterKind::RayScene, o);
}
RasterStatus GetRayAllocation(DeviceHandle d, RayQueryBatch h, RayAllocation& o) noexcept
{
    return RayBytes(d, h, RasterKind::RayBatch, o);
}
} // namespace ludus::graphics::rhi

namespace ludus::graphics::rhi
{
RasterStatus GetRayResourceStats(DeviceHandle device, RayResourceStats& output) noexcept
{
    const auto status = Admission(device, false);
    if (status != RasterStatus::Ready)
    {
        return status;
    }
    if (backend::RayLimits().InlineQueries == false)
    {
        return RasterStatus::Unsupported;
    }
    Collect();
    RayResourceStats result;
    for (usize kind = RASTER_KINDS; kind < KINDS; ++kind)
    {
        const StorageTable<Record>& pool = GetRasterState().Records[kind];
        for (usize slot = 0; slot < pool.GetSize(); ++slot)
        {
            const auto& record = pool[slot];
            if (record.Owner == 0 || record.Ray.Get() == nullptr)
            {
                continue;
            }
            const auto bytes = record.Ray->Allocation.ResidentBytes;
            if (bytes > ~usize{0} - result.ResidentBytes)
            {
                return RasterStatus::CapacityExceeded;
            }
            result.ResidentBytes += bytes;
            if (record.Published == false)
            {
                result.DetachedBytes += bytes;
            }
            if (record.Status == RasterStatus::Pending)
            {
                const auto scratch = record.Ray->Allocation.ScratchBytes;
                if (scratch > ~usize{0} - result.BuildScratchBytes)
                {
                    return RasterStatus::CapacityExceeded;
                }
                result.BuildScratchBytes += scratch;
            }
            if (kind == static_cast<usize>(RasterKind::RayGeometry))
            {
                ++result.Geometries;
            }
            else if (kind == static_cast<usize>(RasterKind::RayScene))
            {
                ++result.Scenes;
            }
            else if (kind == static_cast<usize>(RasterKind::RayBatch))
            {
                ++result.Batches;
            }
        }
    }
    output = result;
    return RasterStatus::Ready;
}
} // namespace ludus::graphics::rhi
