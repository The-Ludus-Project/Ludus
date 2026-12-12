#pragma once

#include "gpu_pass_timing_buffer.h"
#include "measurement.h"
#include <ludus/foundation/time/time.hpp>

// Thanks to Apple, "Sampling GPU data into counter sample buffers", Metal:
// https://developer.apple.com/documentation/metal/sampling-gpu-data-into-counter-sample-buffers
// Stage-boundary attachments measure physical encoder stages. Overlapping render
// stages form one elapsed envelope, never a sum.
// Thanks also to Apple, "Converting GPU timestamps into CPU time", Metal:
// https://developer.apple.com/documentation/metal/converting-gpu-timestamps-into-cpu-time
// Adopted: interpolate counter timestamps between two sampleTimestamps:gpuTimestamp:
// pairs. Ludus departs by mapping onto the NowTicks clock (CLOCK_MONOTONIC_RAW-based),
// whose epoch differs from Metal's CPU timestamps, and rejects calibrations whose
// bracketing reads are too slow or span a sleep.
namespace ludus::graphics::rhi::backend
{
namespace
{
constexpr usize PASS_SAMPLE_STRIDE = 4;
constexpr usize FRAGMENT_END_SAMPLE = PASS_SAMPLE_STRIDE - 1;
constexpr usize PASS_SAMPLE_COUNT = MAX_GPU_TIMED_PASSES * PASS_SAMPLE_STRIDE;
/// One device/CPU timestamp pair bracketed by NowTicks reads.
struct ClockSample final
{
    uint64 Ticks = 0;
    uint64 ReadGapNanoseconds = 0;
    MTLTimestamp CpuTimestamp = 0;
    MTLTimestamp DeviceTimestamp = 0;
};
/// Pass timing, debug labels and submit clock of one Metal owner (R14c).
struct GpuScopeMetalState final
{
    internal::GpuPassTimingBuffer PassTimings;
    id<MTLCounterSampleBuffer> PassSamplesOrNull = nil;
    id<MTLCounterSampleBuffer> StatisticsOrNull = nil;
    bool HasCheckedStatistics = false;
    bool HasVertexCounter = false;
    bool HasFragmentCounter = false;
    bool HasPassingCounter = false;
    id<MTLCommandBuffer> PassCommandOrNull = nil;
    /// Innermost open scope name, which labels each new encoder; nil without a scope.
    NSString* PassLabelOrNull = nil;
    /// Command-buffer debug group per open scope, outermost first; entries past the depth are nil.
    StaticArray<NSString*, MAX_GPU_SCOPE_DEPTH> ScopeLabels;
    /// Untimed logical-pass groups pushed on the frame encoder; closed before the encoder ends.
    uint32 PassLabelDepth = 0;
    /// Open scopes, outermost first, that are also debug groups on the frame encoder. A
    /// compatibility draw records into the encoder BeginFrame opened before any scope, which a
    /// command-buffer group cannot contain; closed before the encoder ends.
    uint32 ScopeEncoderDepth = 0;
    ClockSample PassSubmitClock;
    bool HasPassSubmitClock = false;
};
StaticArray<GpuScopeMetalState, MAX_DEVICE_OWNERS> gGpuScopeMetalStates{};
/// The pass timing state of the bound owner slot.
GpuScopeMetalState& GetGpuScopeMetal() noexcept
{
    return gGpuScopeMetalStates[internal::GetBoundOwnerSlot()];
}
void ClearScopeLabels() noexcept
{
    for (usize index = 0; index < GetGpuScopeMetal().ScopeLabels.GetSize(); ++index)
    {
        GetGpuScopeMetal().ScopeLabels[index] = nil;
    }
    GetGpuScopeMetal().PassLabelOrNull = nil;
}
bool SampleClocks(ClockSample& outSample) noexcept
{
    const uint64 before = foundation::time::NowTicks();
    MTLTimestamp cpu = 0;
    MTLTimestamp device = 0;
    [GetMetal().Device sampleTimestamps:&cpu gpuTimestamp:&device];
    const uint64 after = foundation::time::NowTicks();
    if (after < before || device == 0)
    {
        return false;
    }
    outSample =
    {
        .Ticks = before + (after - before) / 2,
        .ReadGapNanoseconds = after - before,
        .CpuTimestamp = cpu,
        .DeviceTimestamp = device,
    };
    return true;
}
/// Validates the submit/completion pair. Metal CPU timestamps exclude sleep while NowTicks
/// includes it, so differing elapsed times identify a discontinuity between the samples.
bool IsCalibrationValid(const ClockSample& first, const ClockSample& last, uint64& outUncertainty) noexcept
{
    if (last.Ticks <= first.Ticks || last.DeviceTimestamp <= first.DeviceTimestamp ||
        last.CpuTimestamp < first.CpuTimestamp)
    {
        return false;
    }
    const uint64 elapsedTicks = last.Ticks - first.Ticks;
    const uint64 elapsedCpu = last.CpuTimestamp - first.CpuTimestamp;
    const uint64 difference = elapsedTicks > elapsedCpu ? elapsedTicks - elapsedCpu : elapsedCpu - elapsedTicks;
    const uint64 largerGap =
        first.ReadGapNanoseconds > last.ReadGapNanoseconds ? first.ReadGapNanoseconds : last.ReadGapNanoseconds;
    if (difference > first.ReadGapNanoseconds + last.ReadGapNanoseconds ||
        largerGap > internal::MAX_CLOCK_UNCERTAINTY_NANOSECONDS)
    {
        return false;
    }
    outUncertainty = (largerGap + 1) / 2;
    return true;
}
/// The shared interpolation's view of a sample. Metal timestamps are full 64-bit nanoseconds.
internal::ClockCalibration ToCalibration(const ClockSample& sample) noexcept
{
    return { .Ticks = sample.Ticks, .DeviceTimestamp = sample.DeviceTimestamp };
}
} // namespace
void ResetPassTimings() noexcept
{
    GetGpuScopeMetal().PassSamplesOrNull = nil;
    GetGpuScopeMetal().StatisticsOrNull = nil;
    GetGpuScopeMetal().HasCheckedStatistics = false;
    GetGpuScopeMetal().HasVertexCounter = false;
    GetGpuScopeMetal().HasFragmentCounter = false;
    GetGpuScopeMetal().HasPassingCounter = false;
    GetGpuScopeMetal().PassCommandOrNull = nil;
    GetGpuScopeMetal().PassLabelOrNull = nil;
    ClearScopeLabels();
    GetGpuScopeMetal().PassLabelDepth = 0;
    GetGpuScopeMetal().ScopeEncoderDepth = 0;
    GetGpuScopeMetal().HasPassSubmitClock = false;
    GetGpuScopeMetal().PassTimings.Reset();
}
// Thanks to Apple, Metal MTLCounters.h, MTLCounterResultStatistic. Difference each
// counter over its own stage, never across the potentially overlapping stages.
bool TryMeasureCounter(uint64 begin, uint64 end, uint64& outCount) noexcept
{
    if (begin == MTLCounterErrorValue || end == MTLCounterErrorValue || end < begin)
    {
        return false;
    }
    outCount = end - begin;
    return true;
}
void ReadPassStatistics(GpuPassTimings& inoutReport) noexcept
{
    if (inoutReport.HasVertexQueries == false && inoutReport.HasFragmentQueries == false &&
        inoutReport.HasOcclusionQueries == false)
    {
        return;
    }
    const usize count = inoutReport.Count * PASS_SAMPLE_STRIDE;
    NSData* dataOrNull = [GetGpuScopeMetal().StatisticsOrNull resolveCounterRange:NSMakeRange(0, count)];
    if (dataOrNull == nil || dataOrNull.length != count * sizeof(MTLCounterResultStatistic))
    {
        return;
    }
    const uint8* bytes = static_cast<const uint8*>(dataOrNull.bytes);
    for (usize index = 0; index < inoutReport.Count; ++index)
    {
        GpuPassTiming& pass = inoutReport.Passes[index];
        if (pass.Kind != GpuPassKind::Raster)
        {
            continue;
        }
        StaticArray<MTLCounterResultStatistic, PASS_SAMPLE_STRIDE> values;
        std::memcpy(values.GetData(), bytes + index * sizeof(values), sizeof(values));
        profiling::GpuPassStatistics& counts = pass.Statistics;
        counts.HasVertexInvocations =
            TryMeasureCounter(values[0].vertexInvocations, values[1].vertexInvocations, counts.VertexInvocations);
        counts.HasFragmentInvocations = TryMeasureCounter(values[2].fragmentInvocations,
                                                          values[FRAGMENT_END_SAMPLE].fragmentInvocations,
                                                          counts.FragmentInvocations);
        counts.HasPassingSamples = TryMeasureCounter(values[2].fragmentsPassed,
                                                     values[FRAGMENT_END_SAMPLE].fragmentsPassed,
                                                     counts.PassingSamples);
    }
}
GpuPassTimings PollPassTimings() noexcept
{
    GpuPassTimings& report = GetGpuScopeMetal().PassTimings.GetReport();
    if (report.State != GpuTimingState::Pending)
    {
        return report;
    }
    if (GetGpuScopeMetal().PassCommandOrNull.status == MTLCommandBufferStatusError)
    {
        report.State = GpuTimingState::Failed;
        for (usize index = 0; index < report.Count; ++index)
        {
            report.Passes[index].Timing.State = GpuTimingState::Failed;
        }
        GetGpuScopeMetal().HasPassSubmitClock = false;
        static_cast<void>(CheckCommand(GetGpuScopeMetal().PassCommandOrNull));
    }
    else if (GetGpuScopeMetal().PassCommandOrNull.status == MTLCommandBufferStatusCompleted)
    {
        NSData* dataOrNull = [GetGpuScopeMetal().PassSamplesOrNull
            resolveCounterRange:NSMakeRange(0, report.Count * PASS_SAMPLE_STRIDE)];
        ClockSample completionClock;
        uint64 uncertainty = 0;
        const bool isCalibrated =
            GetGpuScopeMetal().HasPassSubmitClock == true && SampleClocks(completionClock) == true &&
            IsCalibrationValid(GetGpuScopeMetal().PassSubmitClock, completionClock, uncertainty) == true;
        for (usize index = 0; index < report.Count; ++index)
        {
            GpuTiming& timing = report.Passes[index].Timing;
            timing.State = GpuTimingState::Disjoint;
            timing.TickNanoseconds = 1;
            timing.ValidBits = sizeof(uint64) * CHAR_BIT;
            if (dataOrNull == nil ||
                dataOrNull.length != report.Count * PASS_SAMPLE_STRIDE * sizeof(MTLCounterResultTimestamp))
            {
                continue;
            }
            StaticArray<MTLCounterResultTimestamp, PASS_SAMPLE_STRIDE> values;
            const uint8* bytes = static_cast<const uint8*>(dataOrNull.bytes);
            std::memcpy(values.GetData(), bytes + index * sizeof(values), sizeof(values));
            uint64 start = values[0].timestamp;
            uint64 end = values[1].timestamp;
            bool isValid = start != MTLCounterErrorValue && end != MTLCounterErrorValue;
            if (report.Passes[index].Kind == GpuPassKind::Raster)
            {
                isValid = isValid == true && values[2].timestamp != MTLCounterErrorValue &&
                          values[FRAGMENT_END_SAMPLE].timestamp != MTLCounterErrorValue;
                start = start < values[2].timestamp ? start : values[2].timestamp;
                end = end > values[FRAGMENT_END_SAMPLE].timestamp ? end : values[FRAGMENT_END_SAMPLE].timestamp;
            }
            if (isValid == true && end >= start)
            {
                timing.DurationNanoseconds = static_cast<float64>(end - start);
                timing.State = GpuTimingState::Available;
                GpuPassTiming& pass = report.Passes[index];
                internal::TimestampInterval ticks;
                if (isCalibrated == true &&
                    internal::MapCalibratedInterval(ToCalibration(GetGpuScopeMetal().PassSubmitClock),
                                                    ToCalibration(completionClock),
                                                    sizeof(MTLTimestamp) * CHAR_BIT,
                                                    { .Start = start, .End = end },
                                                    ticks) == true)
                {
                    pass.HasCpuInterval = true;
                    pass.StartTicks = ticks.Start;
                    pass.EndTicks = ticks.End;
                    report.ClockUncertaintyNanoseconds = uncertainty;
                }
            }
        }
        ReadPassStatistics(report);
        report.State = GpuTimingState::Available;
        GetGpuScopeMetal().PassCommandOrNull = nil;
        GetGpuScopeMetal().HasPassSubmitClock = false;
    }
    return report;
}
RasterStatus ArmPassTimings(bool shouldCollectStatistics) noexcept
{
    static_cast<void>(PollPassTimings());
    if (GetMetal().Device == nil)
    {
        return internal::GetStartup().State == StartupState::DeviceLost ? RasterStatus::DeviceLost
                                                                        : RasterStatus::Failed;
    }
    if (GetGpuScopeMetal().PassTimings.CanArm() == false)
    {
        return RasterStatus::InvalidState;
    }
    if ([GetMetal().Device supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary] == NO)
    {
        GetGpuScopeMetal().PassTimings.GetReport() = { .State = GpuTimingState::Unavailable };
        return RasterStatus::Unsupported;
    }
    if (GetGpuScopeMetal().PassSamplesOrNull == nil)
    {
        id<MTLCounterSet> timestampSetOrNull = nil;
        for (id<MTLCounterSet> counterSet in GetMetal().Device.counterSets)
        {
            if ([counterSet.name isEqualToString:MTLCommonCounterSetTimestamp] == YES)
            {
                timestampSetOrNull = counterSet;
                break;
            }
        }
        if (timestampSetOrNull == nil)
        {
            GetGpuScopeMetal().PassTimings.GetReport() = { .State = GpuTimingState::Unavailable };
            return RasterStatus::Unsupported;
        }
        MTLCounterSampleBufferDescriptor* descriptionOrNull = [MTLCounterSampleBufferDescriptor new];
        if (descriptionOrNull == nil)
        {
            return RasterStatus::OutOfMemory;
        }
        descriptionOrNull.counterSet = timestampSetOrNull;
        descriptionOrNull.sampleCount = PASS_SAMPLE_COUNT;
        descriptionOrNull.storageMode = MTLStorageModeShared;
        descriptionOrNull.label = @"Ludus per-pass timestamps";
        NSError* errorOrNull = nil;
        GetGpuScopeMetal().PassSamplesOrNull = [GetMetal().Device newCounterSampleBufferWithDescriptor:descriptionOrNull
                                                                                                 error:&errorOrNull];
        if (GetGpuScopeMetal().PassSamplesOrNull == nil)
        {
            return RasterStatus::OutOfMemory;
        }
    }
    GpuScopeMetalState& state = GetGpuScopeMetal();
    state.PassTimings.Arm();
    if (shouldCollectStatistics == true && state.HasCheckedStatistics == false)
    {
        state.HasCheckedStatistics = true;
        for (id<MTLCounterSet> counterSet in GetMetal().Device.counterSets)
        {
            if ([counterSet.name isEqualToString:MTLCommonCounterSetStatistic] == YES)
            {
                // Apple permits a partial common set. The resolved layout still includes the
                // omitted members, filled with MTLCounterErrorValue.
                for (id<MTLCounter> counter in counterSet.counters)
                {
                    if ([counter.name isEqualToString:MTLCommonCounterVertexInvocations] == YES)
                    {
                        state.HasVertexCounter = true;
                    }
                    else if ([counter.name isEqualToString:MTLCommonCounterFragmentInvocations] == YES)
                    {
                        state.HasFragmentCounter = true;
                    }
                    else if ([counter.name isEqualToString:MTLCommonCounterFragmentsPassed] == YES)
                    {
                        state.HasPassingCounter = true;
                    }
                }
                if (state.HasVertexCounter == false && state.HasFragmentCounter == false &&
                    state.HasPassingCounter == false)
                {
                    break;
                }
                MTLCounterSampleBufferDescriptor* descriptorOrNull = [MTLCounterSampleBufferDescriptor new];
                if (descriptorOrNull != nil)
                {
                    descriptorOrNull.counterSet = counterSet;
                    descriptorOrNull.sampleCount = PASS_SAMPLE_COUNT;
                    descriptorOrNull.storageMode = MTLStorageModeShared;
                    descriptorOrNull.label = @"Ludus per-pass statistics";
                    state.StatisticsOrNull = [GetMetal().Device newCounterSampleBufferWithDescriptor:descriptorOrNull
                                                                                               error:nullptr];
                }
                state.HasCheckedStatistics = state.StatisticsOrNull != nil;
                break;
            }
        }
    }
    GpuPassTimings& report = state.PassTimings.GetReport();
    const bool hasBuffer = shouldCollectStatistics == true && state.StatisticsOrNull != nil;
    report.HasVertexQueries = hasBuffer == true && state.HasVertexCounter == true;
    report.HasFragmentQueries = hasBuffer == true && state.HasFragmentCounter == true;
    report.HasOcclusionQueries = hasBuffer == true && state.HasPassingCounter == true;
    return RasterStatus::Ready;
}
// Thanks to Apple, "pushDebugGroup(_:)" and "label", Metal command-buffer/encoder
// documentation: https://developer.apple.com/documentation/metal/mtlcommandbuffer/pushdebuggroup(_:)
// Each open scope is one nested command-buffer group; encoders take the innermost name.
// Logical passes inside one render encoder use that encoder's own debug groups.
RasterStatus BeginScope(const GpuScopeDescription& scope) noexcept
{
    if (GetGpuScopeMetal().PassTimings.BeginScope(scope) == false)
    {
        return RasterStatus::CapacityExceeded;
    }
    NSString* labelOrNull = [NSString stringWithUTF8String:scope.Name.GetData()];
    if (labelOrNull == nil)
    {
        static_cast<void>(GetGpuScopeMetal().PassTimings.EndScope());
        return RasterStatus::OutOfMemory;
    }
    GetGpuScopeMetal().ScopeLabels[GetGpuScopeMetal().PassTimings.GetDepth() - 1] = labelOrNull;
    GetGpuScopeMetal().PassLabelOrNull = labelOrNull;
    [GetMetal().Command pushDebugGroup:labelOrNull];
    return RasterStatus::Ready;
}
RasterStatus EndScope() noexcept
{
    if (GetGpuScopeMetal().PassTimings.EndScope() == false)
    {
        return RasterStatus::InvalidState;
    }
    const uint32 depth = GetGpuScopeMetal().PassTimings.GetDepth();
    GetGpuScopeMetal().ScopeLabels[depth] = nil;
    GetGpuScopeMetal().PassLabelOrNull = depth == 0 ? nil : GetGpuScopeMetal().ScopeLabels[depth - 1];
    if (GetGpuScopeMetal().ScopeEncoderDepth > depth)
    {
        --GetGpuScopeMetal().ScopeEncoderDepth;
        [GetMetal().Encoder popDebugGroup];
    }
    [GetMetal().Command popDebugGroup];
    return RasterStatus::Ready;
}
internal::GpuScopePosition GetScopePosition() noexcept
{
    return GetGpuScopeMetal().PassTimings.GetPosition();
}
/// Close the open scopes' groups on the frame command buffer before it is committed mid-frame; the scopes
/// stay open and PushScopeGroups reopens them on the replacement command buffer.
void PopScopeGroups() noexcept
{
    for (uint32 index = 0; index < GetGpuScopeMetal().PassTimings.GetDepth(); ++index)
    {
        [GetMetal().Command popDebugGroup];
    }
}
void PushScopeGroups() noexcept
{
    for (uint32 index = 0; index < GetGpuScopeMetal().PassTimings.GetDepth(); ++index)
    {
        [GetMetal().Command pushDebugGroup:GetGpuScopeMetal().ScopeLabels[index]];
    }
}
void BeginPassLabel(const char* name) noexcept
{
    NSString* labelOrNull = GetMetal().Encoder != nil ? [NSString stringWithUTF8String:name] : nil;
    if (labelOrNull != nil)
    {
        [GetMetal().Encoder pushDebugGroup:labelOrNull];
        ++GetGpuScopeMetal().PassLabelDepth;
    }
}
void EndPassLabel() noexcept
{
    if (GetGpuScopeMetal().PassLabelDepth != 0)
    {
        --GetGpuScopeMetal().PassLabelDepth;
        [GetMetal().Encoder popDebugGroup];
    }
}
void ClosePassLabels() noexcept
{
    while (GetGpuScopeMetal().PassLabelDepth != 0)
    {
        EndPassLabel();
    }
    while (GetGpuScopeMetal().ScopeEncoderDepth != 0)
    {
        --GetGpuScopeMetal().ScopeEncoderDepth;
        [GetMetal().Encoder popDebugGroup];
    }
}
// Thanks to Apple, "pushDebugGroup(_:)", MTLCommandEncoder documentation:
// https://developer.apple.com/documentation/metal/mtlcommandencoder/pushdebuggroup(_:)
// Mirror the open scopes on the frame encoder before a compatibility draw, so Xcode groups the
// draw under them. Scopes opened after the last draw get no encoder group, which keeps the
// encoder free of empty groups when a raster pass replaces it.
void OpenScopeEncoderGroups() noexcept
{
    if (GetMetal().Encoder == nil || GetGpuScopeMetal().PassLabelDepth != 0)
    {
        return;
    }
    while (GetGpuScopeMetal().ScopeEncoderDepth < GetGpuScopeMetal().PassTimings.GetDepth())
    {
        [GetMetal().Encoder pushDebugGroup:GetGpuScopeMetal().ScopeLabels[GetGpuScopeMetal().ScopeEncoderDepth]];
        ++GetGpuScopeMetal().ScopeEncoderDepth;
    }
}
void BeginPassTimingFrame() noexcept
{
    GetGpuScopeMetal().PassTimings.BeginFrame();
}
void SubmitPassTimings() noexcept
{
    // Scopes never span submission: close every region an early return left open.
    PopScopeGroups();
    static_cast<void>(GetGpuScopeMetal().PassTimings.CloseScopes());
    ClearScopeLabels();
    GetGpuScopeMetal().PassTimings.Submit();
    if (GetGpuScopeMetal().PassTimings.GetReport().State == GpuTimingState::Pending &&
        GetGpuScopeMetal().PassCommandOrNull == nil)
    {
        GetGpuScopeMetal().PassCommandOrNull = GetMetal().Command;
        // Sampled before commit, so no operation of this command buffer can precede it.
        GetGpuScopeMetal().HasPassSubmitClock = SampleClocks(GetGpuScopeMetal().PassSubmitClock);
    }
}
void ConfigurePassTiming(MTLRenderPassDescriptor* description) noexcept
{
    const usize index = GetGpuScopeMetal().PassTimings.AddPass(GpuPassKind::Raster);
    if (index < MAX_GPU_TIMED_PASSES)
    {
        MTLRenderPassSampleBufferAttachmentDescriptor* attachment = description.sampleBufferAttachments[0];
        attachment.sampleBuffer = GetGpuScopeMetal().PassSamplesOrNull;
        const usize first = index * PASS_SAMPLE_STRIDE;
        attachment.startOfVertexSampleIndex = first;
        attachment.endOfVertexSampleIndex = first + 1;
        attachment.startOfFragmentSampleIndex = first + 2;
        attachment.endOfFragmentSampleIndex = first + PASS_SAMPLE_STRIDE - 1;
        const GpuPassTimings& report = GetGpuScopeMetal().PassTimings.GetReport();
        if (report.HasVertexQueries == true || report.HasFragmentQueries == true || report.HasOcclusionQueries == true)
        {
            MTLRenderPassSampleBufferAttachmentDescriptor* statistics = description.sampleBufferAttachments[1];
            statistics.sampleBuffer = GetGpuScopeMetal().StatisticsOrNull;
            statistics.startOfVertexSampleIndex = attachment.startOfVertexSampleIndex;
            statistics.endOfVertexSampleIndex = attachment.endOfVertexSampleIndex;
            statistics.startOfFragmentSampleIndex = attachment.startOfFragmentSampleIndex;
            statistics.endOfFragmentSampleIndex = attachment.endOfFragmentSampleIndex;
        }
    }
}
void ConfigurePassTiming(MTLComputePassDescriptor* description, GpuPassKind kind = GpuPassKind::Compute) noexcept
{
    const usize index = GetGpuScopeMetal().PassTimings.AddPass(kind);
    if (index < MAX_GPU_TIMED_PASSES)
    {
        MTLComputePassSampleBufferAttachmentDescriptor* attachment = description.sampleBufferAttachments[0];
        attachment.sampleBuffer = GetGpuScopeMetal().PassSamplesOrNull;
        attachment.startOfEncoderSampleIndex = index * PASS_SAMPLE_STRIDE;
        attachment.endOfEncoderSampleIndex = index * PASS_SAMPLE_STRIDE + 1;
    }
}
} // namespace ludus::graphics::rhi::backend
