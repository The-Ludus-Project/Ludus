#include <cstring>
#include <ludus/foundation/profiling/integration.hpp>
#include <ludus/foundation/profiling/perfetto_export.hpp>
#include <ludus/foundation/profiling/profiling_config.hpp>
#include <ludus/foundation/profiling/trace_system.hpp>

#include "internal/memory_gauge.hpp"
#include "internal/recorder.hpp"
#include "internal/trace_chunk.hpp"
#include "internal/trace_event.hpp"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/stable_sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/memory/allocation_statistics.hpp>

#include <ludus/foundation/strings/utf8.hpp>

#include <cstdio>
#include <string>

// -----------------------------------------------------------------------------
// Thanks to Google/Chromium contributors, "Trace Event Format", duration,
// instant and flow events, for the phase/track/timestamp interchange contract:
// The publisher maintains this living specification (consulted 2026-10-11):
// https://docs.google.com/document/d/1CvAClvFfyA5R-PhYUmn5OOQtYMH4h6I0nSsKchNAySU/preview
// Thanks also to Perfetto contributors, "Visualizing external trace formats with
// Perfetto", "Chrome JSON format", pinned documentation confirming those fields
// and supported phases, with a reference to the original specification:
// https://github.com/google/perfetto/blob/59400b15c6ff8186ba0bba69f78c2cd454eea8b4/docs/getting-started/other-formats.md
// Adopt Chrome JSON
// B/E, instant and flow records; synthesized incomplete ends are Ludus policy.
// Design owner: docs/architecture/profiling-final.md.
//
// Perfetto / Chrome Trace Event JSON exporter (final design §16 primary path).
//
// This is the ANALYSIS + VISUALIZATION-export layer: it runs entirely off the
// hot path, after EndCapture(). It drains the recorder's chunks, orders each
// thread's events by timestamp, and emits the Chrome Trace Event format that
// ui.perfetto.dev and chrome://tracing consume directly. The hierarchical tree,
// inclusive/exclusive time, and calls-per-frame are RECONSTRUCTED by the viewer
// from the ordered B/E stream (C1: tree is a derived view, never stored).
//
// Mapping:
//   Begin  -> phase "B"   (viewer stacks these per thread -> the tree)
//   End    -> phase "E"
//   Instant-> phase "i"   (scope "t")
//   FrameMark -> phase "i" on a synthetic "Frames" name (a frame boundary; D7)
//   FlowOut/FlowIn -> phases "s"/"f" with a shared id (cross-context links; C5)
//   Counter -> phase "C" with args {"value": N} (timeline counter sample)
//   MemoryGauge -> one phase "C" event per domain sample, named "Memory/<domain>",
//              whose args are that sample's metrics; the coverage manifest goes
//              in the top-level "metadata" object (memory profiling phase 1)
//   registered thread names -> metadata "M" thread_name records
//   calibrated GpuTraceSample passes -> phase "X" complete slices on GPU execution
//              lanes (pid 2); uncalibrated samples stay duration counters
//
// Incomplete scopes (a Begin with no End when the capture ends, or a dropped
// chunk) are closed with a synthesized "E" carrying an "incomplete" arg so the
// duration is visibly untrustworthy rather than silently fabricated (§6, G13).
//
// Growable event/chunk buffers use Ludus::Array.
// std::string is still used for the JSON output buffer and the file path: it is
// slated for a Ludus String (ADR 0003) and stays until that exists; this is a
// cold, off-hot-path .cpp (never a public header). <cstdio> for the file write
// is within the STL policy on this cold path.
// -----------------------------------------------------------------------------

namespace ludus::foundation::profiling
{

namespace
{

using internal::TraceChunk;
using internal::TraceEvent;
using internal::TraceEventKind;
using internal::TraceRecorder;

struct FlatEvent
{
    uint64 Ticks;
    uint32 ThreadId;
    uint32 SiteId;
    uint16 Kind;
    uint16 Flags;
    uint64 Aux;
};

void AppendJsonEscaped(std::string& out, std::string_view text) noexcept
{
    for (const char c : text)
    {
        switch (c)
        {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\t':
                out += "\\t";
                break;
            case '\r':
                out += "\\r";
                break;
            default:
                out += c;
                break;
        }
    }
}

void AppendUint(std::string& out, uint64 value) noexcept
{
    char buffer[24];
    const int n = std::snprintf(buffer, sizeof(buffer), "%llu", static_cast<unsigned long long>(value));
    if (n > 0)
    {
        out.append(buffer, static_cast<usize>(n));
    }
}

// Chrome trace timestamps are microseconds (floating allowed). We keep integer
// ns internally and convert to a fixed-point microsecond string so sub-µs
// precision survives (ns / 1000 with three decimals).
void AppendMicros(std::string& out, uint64 ticksNs) noexcept
{
    const uint64 whole = ticksNs / 1000ull;
    const uint64 frac = ticksNs % 1000ull;
    char buffer[40];
    const int n = std::snprintf(buffer,
                                sizeof(buffer),
                                "%llu.%03llu",
                                static_cast<unsigned long long>(whole),
                                static_cast<unsigned long long>(frac));
    if (n > 0)
    {
        out.append(buffer, static_cast<usize>(n));
    }
}

// One Chrome trace-event object's data. Bundled into a struct (rather than a
// long list of same-typed scalars) so the numeric fields cannot be transposed
// at a call site.
struct ChromeEvent
{
    std::string_view Name;
    char Phase = 'i'; // "B"/"E"/"i"/"s"/"f"
    uint32 ThreadId = 0;
    uint64 TicksNs = 0;
    uint64 FlowId = 0;
    uint64 CounterValue = 0;
    bool IsIncomplete = false;
    bool IsHitchTrigger = false;
    uint32 SiteId = 0;
    uint64 FrameId = 0;
};

void AppendThreadName(std::string& inoutJson, bool& inoutIsFirst, uint32 threadId, std::string_view name) noexcept
{
    if (inoutIsFirst == false)
    {
        inoutJson += ",\n";
    }
    inoutIsFirst = false;
    inoutJson += "  {\"pid\":1,\"tid\":";
    AppendUint(inoutJson, threadId);
    inoutJson += ",\"ph\":\"M\",\"name\":\"thread_name\",\"args\":{\"name\":\"";
    AppendJsonEscaped(inoutJson, name);
    inoutJson += "\"}}";
}

void AppendEventObject(std::string& out, bool& first, const ChromeEvent& event) noexcept
{
    if (first == false)
    {
        out += ",\n";
    }
    first = false;
    out += "  {\"pid\":1,\"tid\":";
    AppendUint(out, event.ThreadId);
    out += ",\"ts\":";
    AppendMicros(out, event.TicksNs);
    out += ",\"ph\":\"";
    out += event.Phase;
    out += "\",\"name\":\"";
    AppendJsonEscaped(out, event.Name.empty() ? std::string_view{"?"} : event.Name);
    out += '"';
    if (event.Phase == 'i')
    {
        out += ",\"s\":\"t\"";
    }
    if (event.Phase == 's' || event.Phase == 'f')
    {
        out += ",\"cat\":\"flow\",\"id\":";
        AppendUint(out, event.FlowId);
        if (event.Phase == 'f')
        {
            out += ",\"bp\":\"e\"";
        }
    }
    if (event.Phase == 'C')
    {
        out += ",\"args\":{\"value\":";
        AppendUint(out, event.CounterValue);
        out += '}';
    }
    if (event.FrameId != 0)
    {
        out += ",\"args\":{\"frameId\":";
        AppendUint(out, event.FrameId);
        if (event.IsHitchTrigger == true)
        {
            out += ",\"hitchTrigger\":true";
        }
        out += '}';
    }
    if (event.Phase == 'B' || event.Phase == 'E' || event.IsIncomplete == true)
    {
        out += ",\"args\":{\"siteId\":";
        AppendUint(out, event.SiteId);
        if (event.IsIncomplete == true)
        {
            out += ",\"incomplete\":true";
        }
        out += '}';
    }
    out += '}';
}

// One domain sample being written as a single counter event. Its metric events
// are consecutive in a thread's ordered stream, share one timestamp and are
// emitted in increasing metric order, so a repeated or lower metric starts the
// next sample even when a coarse clock gives two samples the same tick.
struct GaugeGroup
{
    bool IsOpen = false;
    bool HasArgument = false;
    uint32 ThreadId = 0;
    uint32 DomainId = 0;
    uint32 LastMetric = 0;
    uint64 Ticks = 0;
};

using SeenDomains = foundation::StaticArray<bool, MAX_ALLOCATION_DOMAINS + 1>;

/// GPU process thread ids: duration counters, then one id per execution lane.
constexpr uint32 GPU_COUNTER_THREAD = 1;
constexpr uint32 GPU_FIRST_EXECUTION_THREAD = 2;

void AppendGpuThreadMetadata(std::string& inoutJson, uint32 threadId, std::string_view name) noexcept
{
    inoutJson += ",\n{\"pid\":2,\"tid\":";
    AppendUint(inoutJson, threadId);
    inoutJson += ",\"ph\":\"M\",\"name\":\"thread_name\",\"args\":{\"name\":\"";
    AppendJsonEscaped(inoutJson, name);
    inoutJson += "\"}},\n{\"pid\":2,\"tid\":";
    AppendUint(inoutJson, threadId);
    inoutJson += ",\"ph\":\"M\",\"name\":\"thread_sort_index\",\"args\":{\"sort_index\":";
    AppendUint(inoutJson, threadId);
    inoutJson += "}}";
}

std::string_view GetPassName(const GpuTraceSample& sample) noexcept
{
    return {sample.PassName.GetDataOrNull(), sample.PassName.GetSize()};
}

void AppendPassStatistics(std::string& inoutJson, const GpuTraceSample& sample) noexcept
{
    if (sample.PassName.IsEmpty() == true || sample.IsCompute == true || sample.IsRayTracing == true)
    {
        return;
    }
    const auto appendCount = [&inoutJson](bool hasCount, uint64 value) noexcept {
        if (hasCount == true)
        {
            AppendUint(inoutJson, value);
        }
        else
        {
            inoutJson += "\"unavailable\"";
        }
    };
    inoutJson += ",\"vertexInvocations\":";
    appendCount(sample.Statistics.HasVertexInvocations, sample.Statistics.VertexInvocations);
    inoutJson += ",\"fragmentInvocations\":";
    appendCount(sample.Statistics.HasFragmentInvocations, sample.Statistics.FragmentInvocations);
    inoutJson += ",\"passingSamples\":";
    appendCount(sample.Statistics.HasPassingSamples, sample.Statistics.PassingSamples);
}

/// Totals of the emitted execution slices, bundled so the counts cannot be transposed.
struct GpuExecutionSummary
{
    usize LaneCount = 0;
    usize SliceCount = 0;
    uint64 MaxClockUncertaintyNanoseconds = 0;
};

/// Emits calibrated passes as complete slices. Greedy lane assignment in start order keeps
/// each lane's slices disjoint, so overlapping GPU work sits on separate tracks instead of
/// receiving invented parentage. Returns false only on allocation failure.
bool AppendGpuExecutionSlices(std::string& inoutJson,
                              BorrowedView<const GpuTraceSample> samples,
                              GpuExecutionSummary& outSummary) noexcept
{
    foundation::Array<usize> order;
    for (usize index = 0; index < samples.GetSize(); ++index)
    {
        if (samples[index].HasExecutionInterval == true && order.TryAdd(index) == false)
        {
            return false;
        }
    }
    foundation::Array<usize> scratch;
    if (scratch.TryResize(order.GetSize()) == false ||
        foundation::StableSort(order.GetData(),
                               scratch.GetData(),
                               order.GetSize(),
                               [samples](usize a, usize b) noexcept {
                                   return samples[a].ExecutionStartTicks < samples[b].ExecutionStartTicks;
                               }) == false)
    {
        return false;
    }
    foundation::Array<uint64> laneEnds;
    uint64 maxUncertainty = 0;
    for (const usize index : order)
    {
        const GpuTraceSample& sample = samples[index];
        usize lane = 0;
        while (lane < laneEnds.GetSize() && laneEnds[lane] > sample.ExecutionStartTicks)
        {
            ++lane;
        }
        if (lane == laneEnds.GetSize() && laneEnds.TryAdd(0) == false)
        {
            return false;
        }
        laneEnds[lane] = sample.ExecutionEndTicks;
        maxUncertainty =
            sample.ClockUncertaintyNanoseconds > maxUncertainty ? sample.ClockUncertaintyNanoseconds : maxUncertainty;
        inoutJson += ",\n{\"pid\":2,\"tid\":";
        AppendUint(inoutJson, GPU_FIRST_EXECUTION_THREAD + lane);
        inoutJson += ",\"ph\":\"X\",\"cat\":\"";
        inoutJson += sample.IsRayTracing == true ? "gpu.raytracing"
                     : sample.IsCompute == true  ? "gpu.compute"
                                                 : "gpu.raster";
        inoutJson += "\",\"name\":\"";
        AppendJsonEscaped(inoutJson, GetPassName(sample));
        inoutJson += sample.IsRayTracing == true ? " (Native RT)"
                     : sample.IsCompute == true  ? " (Compute)"
                                                 : " (Raster)";
        inoutJson += "\",\"ts\":";
        AppendMicros(inoutJson, sample.ExecutionStartTicks);
        inoutJson += ",\"dur\":";
        AppendMicros(inoutJson, sample.ExecutionEndTicks - sample.ExecutionStartTicks);
        inoutJson += ",\"args\":{\"frameId\":";
        AppendUint(inoutJson, sample.FrameId);
        inoutJson += ",\"scopeIdentity\":";
        AppendUint(inoutJson, sample.ScopeIdentity);
        inoutJson += ",\"scopePassIndex\":";
        AppendUint(inoutJson, sample.ScopePassIndex);
        inoutJson += ",\"logicalPassCount\":";
        AppendUint(inoutJson, sample.LogicalPassCount);
        inoutJson += ",\"deviceDurationNanoseconds\":";
        AppendUint(inoutJson, sample.DurationNanoseconds);
        inoutJson += ",\"clockUncertaintyNanoseconds\":";
        AppendUint(inoutJson, sample.ClockUncertaintyNanoseconds);
        AppendPassStatistics(inoutJson, sample);
        inoutJson += "}}";
    }
    for (usize lane = 0; lane < laneEnds.GetSize(); ++lane)
    {
        std::string name = "GPU execution (calibrated)";
        if (lane != 0)
        {
            name = "GPU execution (calibrated, overlap ";
            AppendUint(name, lane);
            name += ')';
        }
        AppendGpuThreadMetadata(inoutJson, GPU_FIRST_EXECUTION_THREAD + static_cast<uint32>(lane), name);
    }
    outSummary =
    {
        .LaneCount = laneEnds.GetSize(),
        .SliceCount = order.GetSize(),
        .MaxClockUncertaintyNanoseconds = maxUncertainty,
    };
    return true;
}

void CloseGaugeGroup(std::string& inoutJson, GaugeGroup& inoutGroup) noexcept
{
    if (inoutGroup.IsOpen == true)
    {
        inoutJson += "}}";
        inoutGroup.IsOpen = false;
    }
}

void AppendDomainName(std::string& inoutJson, uint32 domainId) noexcept
{
    RegisteredAllocationDomain entry;
    if (domainId != 0 && TryGetRegisteredAllocationDomain(domainId - 1, entry) == true && entry.NameOrNull != nullptr)
    {
        AppendJsonEscaped(inoutJson, entry.NameOrNull);
        return;
    }
    inoutJson += "domain-";
    AppendUint(inoutJson, domainId);
}

void AppendGaugeMetric(std::string& inoutJson,
                       bool& inoutIsFirst,
                       GaugeGroup& inoutGroup,
                       SeenDomains& inoutSeenDomains,
                       const FlatEvent& event) noexcept
{
    const uint32 domainId = internal::DecodeMemoryGaugeDomain(event.SiteId);
    const uint32 metric = internal::DecodeMemoryGaugeMetric(event.SiteId);
    const bool isSameSample = inoutGroup.IsOpen == true && inoutGroup.ThreadId == event.ThreadId &&
                              inoutGroup.Ticks == event.Ticks && inoutGroup.DomainId == domainId &&
                              metric > inoutGroup.LastMetric;
    if (isSameSample == false)
    {
        CloseGaugeGroup(inoutJson, inoutGroup);
        if (inoutIsFirst == false)
        {
            inoutJson += ",\n";
        }
        inoutIsFirst = false;
        inoutJson += "  {\"pid\":1,\"tid\":";
        AppendUint(inoutJson, event.ThreadId);
        inoutJson += ",\"ts\":";
        AppendMicros(inoutJson, event.Ticks);
        inoutJson += ",\"ph\":\"C\",\"name\":\"Memory/";
        AppendDomainName(inoutJson, domainId);
        inoutJson += "\",\"args\":{";
        inoutGroup.IsOpen = true;
        inoutGroup.HasArgument = false;
        inoutGroup.ThreadId = event.ThreadId;
        inoutGroup.DomainId = domainId;
        inoutGroup.Ticks = event.Ticks;
        if (domainId < inoutSeenDomains.GetSize())
        {
            inoutSeenDomains[domainId] = true;
        }
    }
    if (inoutGroup.HasArgument == true)
    {
        inoutJson += ',';
    }
    inoutGroup.HasArgument = true;
    inoutGroup.LastMetric = metric;
    inoutJson += '"';
    inoutJson += internal::GetMemoryGaugeMetricName(metric);
    inoutJson += "\":";
    AppendUint(inoutJson, event.Aux);
}

// Coverage manifest for exported gauges: what the samples include, what they
// cannot include, and how to read them. Registry names are restricted to a
// JSON-safe character set; they are escaped anyway.
void AppendMemoryGaugeMetadata(std::string& inoutJson, const SeenDomains& seenDomains) noexcept
{
    inoutJson += ",\"metadata\":{\"ludus-memory-gauges\":{\"schema\":";
    AppendUint(inoutJson, internal::MEMORY_GAUGE_SCHEMA_VERSION);
    inoutJson += ",\"metric\":\"requested-bytes\"";
    inoutJson += ",\"sampling\":\"relaxed per-field samples; exact only at a caller-established quiescent boundary\"";
    inoutJson += ",\"peaks\":\"per-domain high-water marks; never sum them into a process peak\"";
    inoutJson += ",\"validity\":{\"0\":\"valid\",\"1\":\"saturated\",\"2\":\"accounting-error\"}";
    inoutJson += ",\"coverage\":\"registered allocation domains only; no measured whole-process denominator\"";
    inoutJson += ",\"includedDomains\":[";
    bool isFirstDomain = true;
    for (usize domainId = 1; domainId < seenDomains.GetSize(); ++domainId)
    {
        if (seenDomains[domainId] == false)
        {
            continue;
        }
        if (isFirstDomain == false)
        {
            inoutJson += ',';
        }
        isFirstDomain = false;
        inoutJson += "{\"id\":";
        AppendUint(inoutJson, domainId);
        inoutJson += ",\"name\":\"";
        AppendDomainName(inoutJson, static_cast<uint32>(domainId));
        inoutJson += "\"}";
    }
    inoutJson += "],\"excludedPaths\":[";
    for (usize index = 0; index < GetAllocationCoverageExclusionCount(); ++index)
    {
        const AllocationCoverageExclusion& exclusion = GetAllocationCoverageExclusion(index);
        if (index != 0)
        {
            inoutJson += ',';
        }
        inoutJson += "{\"name\":\"";
        AppendJsonEscaped(inoutJson, exclusion.Name);
        inoutJson += "\",\"reason\":\"";
        AppendJsonEscaped(inoutJson, exclusion.Reason);
        inoutJson += "\"}";
    }
    inoutJson += "]}}";
}

void AppendHitchCoverage(std::string& inoutJson,
                         const internal::HitchWindow& window,
                         const TraceHealth& health,
                         uint64 firstCompleteBoundary,
                         uint64 lastCompleteBoundary) noexcept
{
    const uint64 trigger = window.TriggerFrameId;
    const bool hasPreTriggerCoverage = trigger > window.Options.PreTriggerFrames && firstCompleteBoundary != 0 &&
                                       firstCompleteBoundary < trigger - window.Options.PreTriggerFrames &&
                                       lastCompleteBoundary >= trigger;
    const bool hasPostTriggerCoverage = trigger != 0 && lastCompleteBoundary >= trigger &&
                                        firstCompleteBoundary <= trigger &&
                                        lastCompleteBoundary - trigger >= window.Options.PostTriggerFrames;
    inoutJson += ",\"ludusHitchCapture\":{\"frameBudgetNanoseconds\":";
    AppendUint(inoutJson, window.Options.FrameBudgetNanoseconds);
    inoutJson += ",\"preTriggerFrames\":";
    AppendUint(inoutJson, window.Options.PreTriggerFrames);
    inoutJson += ",\"postTriggerFrames\":";
    AppendUint(inoutJson, window.Options.PostTriggerFrames);
    inoutJson += ",\"triggerFrameId\":";
    AppendUint(inoutJson, trigger);
    inoutJson += ",\"lastObservedFrameId\":";
    AppendUint(inoutJson, window.LastFrameId);
    inoutJson += ",\"firstCompleteBoundaryFrameId\":";
    AppendUint(inoutJson, firstCompleteBoundary);
    inoutJson += ",\"lastCompleteBoundaryFrameId\":";
    AppendUint(inoutJson, lastCompleteBoundary);
    inoutJson += ",\"preTriggerCoverage\":";
    inoutJson += hasPreTriggerCoverage == true ? "\"complete\"" : "\"unavailable\"";
    inoutJson += ",\"postTriggerCoverage\":";
    inoutJson += hasPostTriggerCoverage == true ? "\"complete\"" : "\"unavailable\"";
    inoutJson += ",\"eventsRecorded\":";
    AppendUint(inoutJson, health.EventsRecorded);
    inoutJson += ",\"eventsDropped\":";
    AppendUint(inoutJson, health.EventsDropped);
    inoutJson += ",\"eventsEvicted\":";
    AppendUint(inoutJson, health.EventsEvicted);
    inoutJson += ",\"evictedThroughNanoseconds\":";
    AppendUint(inoutJson, health.EvictedThroughNanoseconds);
    inoutJson += ",\"reservedBytes\":";
    AppendUint(inoutJson, health.ReservedBytes);
    inoutJson += '}';
}

} // namespace

bool HasUnexportedTrace() noexcept
{
    return TraceRecorder::Instance().HasPublishedChunks();
}

bool SerializePerfettoTrace(Array<uint8>& outBytes,
                            BorrowedView<const GpuTraceSample> samples,
                            const GpuTraceCoverage& coverage,
                            bool shouldIncludeCpu) noexcept
{
    bool canSerialize = false;
    if constexpr (LUDUS_PROFILING_ENABLED != 0)
    {
        canSerialize = samples.IsValid() == true && IsCaptureActive() == false;
    }
    if (canSerialize == false)
    {
        return false;
    }
    for (usize index = 0; index < samples.GetSize(); ++index)
    {
        const GpuTraceSample& sample = samples[index];
        const bool hasStatistics = sample.Statistics.HasVertexInvocations == true ||
                                   sample.Statistics.HasFragmentInvocations == true ||
                                   sample.Statistics.HasPassingSamples == true;
        if ((hasStatistics == true &&
             (sample.PassName.IsEmpty() == true || sample.IsCompute == true || sample.IsRayTracing == true)) ||
            sample.FrameId == 0 || sample.DeviceSession == 0 || sample.CollectionTicks < sample.SubmissionTicks ||
            sample.PassName.IsValid() == false || sample.LogicalPassCount == 0 ||
            ((sample.ScopeIdentity == 0) != sample.PassName.IsEmpty()) ||
            (sample.HasExecutionInterval == true &&
             (sample.PassName.IsEmpty() == true || sample.ExecutionEndTicks < sample.ExecutionStartTicks)))
        {
            return false;
        }
    }
    for (usize index = 0; index < samples.GetSize(); ++index)
    {
        const GpuTraceSample& sample = samples[index];
        if (sample.PassName.IsEmpty() == false)
        {
            const std::string_view name(sample.PassName.GetDataOrNull(), sample.PassName.GetSize());
            Utf8View validated;
            usize errorOffset = 0;
            if (ValidateUtf8(name, validated, errorOffset) != StringStatus::Ok ||
                ValidateCString(name) != StringStatus::Ok)
            {
                return false;
            }
        }
    }
    TraceRecorder& recorder = TraceRecorder::Instance();

    // Drain every full chunk. Flatten to a single Vector we can stable-sort by
    // (threadId, ticks) so each thread's B/E stream is monotonic — the viewer
    // relies on ordering to nest slices. FlatEvent is a POD, so Vector growth
    // relocates it with a single memcpy.
    //
    // The full-chunk stack is LIFO, and each producer publishes its own chunks
    // in recording order, so flattening the drained list back to front restores
    // every thread's recording order. The stable sort then keeps equal-tick
    // events (an End and the next Begin on a fast clock) in recorded order
    // across a chunk boundary instead of emitting an End before its Begin.
    foundation::Array<TraceChunk*> drained;
    for (TraceChunk* chunkOrNull = shouldIncludeCpu == true ? recorder.DrainFullChunks() : nullptr;
         chunkOrNull != nullptr;
         chunkOrNull = chunkOrNull->PoolNextOrNull)
    {
        drained.Add(chunkOrNull);
    }
    foundation::Array<FlatEvent> events;
    for (usize chunkIndex = drained.GetSize(); chunkIndex > 0; --chunkIndex)
    {
        const TraceChunk& chunk = *drained[chunkIndex - 1];
        for (uint32 i = 0; i < chunk.Count; ++i)
        {
            const TraceEvent& e = chunk.Events[i];
            events.Add(FlatEvent{e.Ticks, chunk.ThreadId, e.SiteId, e.Kind, e.Flags, e.Aux});
        }
    }

    // Recycle chunks back to the pool now that we've copied their events.
    for (TraceChunk* c : drained)
    {
        recorder.RecycleChunk(c);
    }

    if (events.IsEmpty() == true && samples.IsEmpty() == true)
    {
        return false;
    }

    foundation::Array<FlatEvent> scratch;
    if (scratch.TryResize(events.GetSize()) == false)
    {
        return false;
    }
    if (foundation::StableSort(events.GetData(),
                               scratch.GetData(),
                               events.GetSize(),
                               [](const FlatEvent& a, const FlatEvent& b) noexcept {
                                   if (a.ThreadId != b.ThreadId)
                                   {
                                       return a.ThreadId < b.ThreadId;
                                   }
                                   return a.Ticks < b.Ticks;
                               }) == false)
    {
        return false;
    }

    std::string out;
    out.reserve(events.size() * 96 + 256);
    out += "{\"traceEvents\":[\n";
    bool first = true;
    for (usize threadIndex = 0; shouldIncludeCpu == true && threadIndex < recorder.ThreadCount(); ++threadIndex)
    {
        const uint32 threadId = recorder.ThreadIdAt(threadIndex);
        const std::string_view threadName = recorder.ThreadName(threadId);
        if (threadName.empty() == false)
        {
            AppendThreadName(out, first, threadId, threadName);
        }
    }

    const TraceHealth traceHealth = shouldIncludeCpu == true ? recorder.Health() : TraceHealth{};
    const internal::HitchWindow& hitchWindow = recorder.GetHitchWindow();
    uint64 firstCompleteBoundary = 0;
    uint64 lastCompleteBoundary = 0;
    foundation::Array<uint32> openSites;
    uint32 currentThread = events.IsEmpty() == true ? 0 : events.GetFirst().ThreadId;
    GaugeGroup gaugeGroup;
    SeenDomains seenDomains{};
    bool hasMemoryGauges = false;

    uint64 lastTicks = events.IsEmpty() == true ? 0 : events.GetFirst().Ticks;

    const auto closeIncomplete = [&]() noexcept {
        const uint32 site = openSites.GetLast();
        ChromeEvent end;
        end.Name = recorder.SiteName(site);
        end.Phase = 'E';
        end.ThreadId = currentThread;
        end.TicksNs = lastTicks;
        end.SiteId = site;
        end.IsIncomplete = true;
        AppendEventObject(out, first, end);
        openSites.RemoveLast();
    };
    const auto flushOpen = [&]() noexcept {
        while (openSites.IsEmpty() == false)
        {
            closeIncomplete();
        }
    };

    for (const FlatEvent& e : events)
    {
        if (static_cast<TraceEventKind>(e.Kind) != TraceEventKind::MemoryGauge || e.ThreadId != currentThread)
        {
            CloseGaugeGroup(out, gaugeGroup);
        }
        if (e.ThreadId != currentThread)
        {
            flushOpen();
            currentThread = e.ThreadId;
        }
        lastTicks = e.Ticks;
        const std::string_view name = recorder.SiteName(e.SiteId);

        ChromeEvent ce;
        ce.Name = name;
        ce.ThreadId = e.ThreadId;
        ce.TicksNs = e.Ticks;

        switch (static_cast<TraceEventKind>(e.Kind))
        {
            case TraceEventKind::Begin:
                if (openSites.TryAdd(e.SiteId) == false)
                {
                    return false;
                }
                ce.Phase = 'B';
                ce.SiteId = e.SiteId;
                AppendEventObject(out, first, ce);
                break;
            case TraceEventKind::End: {
                ce.SiteId = e.SiteId;
                if (openSites.IsEmpty() == true || openSites.GetLast() != e.SiteId)
                {
                    // An orphan must never pop a different viewer scope.
                    ce.IsIncomplete = true;
                }
                else
                {
                    ce.Phase = 'E';
                    openSites.RemoveLast();
                }
                AppendEventObject(out, first, ce);
                break;
            }
            case TraceEventKind::Instant:
                AppendEventObject(out, first, ce);
                break;
            case TraceEventKind::FrameMark:
                ce.Name = std::string_view{"FrameMark"};
                ce.FrameId = e.Aux;
                ce.IsHitchTrigger = ce.FrameId != 0 && ce.FrameId == hitchWindow.TriggerFrameId;
                if (ce.FrameId != 0 && traceHealth.EventsDropped == 0 &&
                    (traceHealth.EventsEvicted == 0 || e.Ticks > traceHealth.EvictedThroughNanoseconds))
                {
                    if (firstCompleteBoundary == 0)
                    {
                        firstCompleteBoundary = ce.FrameId;
                    }
                    lastCompleteBoundary = ce.FrameId;
                }
                AppendEventObject(out, first, ce);
                break;
            case TraceEventKind::FlowOut:
                // Emit the flow start.
                ce.Phase = 's';
                ce.FlowId = e.Aux;
                AppendEventObject(out, first, ce);
                break;
            case TraceEventKind::FlowIn:
                ce.Phase = 'f';
                ce.FlowId = e.Aux;
                AppendEventObject(out, first, ce);
                break;
            case TraceEventKind::Counter:
                ce.Phase = 'C';
                ce.CounterValue = e.Aux;
                AppendEventObject(out, first, ce);
                break;
            case TraceEventKind::MemoryGauge:
                AppendGaugeMetric(out, first, gaugeGroup, seenDomains, e);
                hasMemoryGauges = true;
                break;
        }
    }
    CloseGaugeGroup(out, gaugeGroup);
    flushOpen();
    (void)lastTicks;

    // Thanks to Perfetto contributors, "Visualizing external trace formats", Chrome JSON:
    // https://perfetto.dev/docs/getting-started/other-formats
    // Counters carry durations at a submission attribution marker. Only passes with a
    // validated CPU-clock calibration also become execution slices (profiling-final.md P3).
    usize frameSampleCount = 0;
    usize passSampleCount = 0;
    GpuExecutionSummary executionSummary;
    if (samples.IsEmpty() == false)
    {
        if (first == false)
        {
            out += ",\n";
        }
        out += "{\"pid\":2,\"ph\":\"M\",\"name\":\"process_name\",\"args\":{\"name\":\"GPU\"}}";
        AppendGpuThreadMetadata(out, GPU_COUNTER_THREAD, "GPU viewport durations (submission attribution)");
        for (usize index = 0; index < samples.GetSize(); ++index)
        {
            const GpuTraceSample& sample = samples[index];
            const bool isFrame = sample.PassName.IsEmpty();
            const auto appendCounter = [&](const char* metric, uint64 value) noexcept {
                out += ",\n{\"pid\":2,\"tid\":1,\"ph\":\"C\",\"name\":\"GPU/";
                if (isFrame == true)
                {
                    out += "Frame";
                }
                else
                {
                    out += "Pass/";
                    AppendJsonEscaped(out, GetPassName(sample));
                    out += " [";
                    AppendUint(out, sample.ScopeIdentity);
                    out += ':';
                    AppendUint(out, sample.ScopePassIndex);
                    out += sample.IsRayTracing == true ? ":NativeRT]/"
                           : sample.IsCompute == true  ? ":Compute]/"
                                                       : ":Raster]/";
                }
                out += metric;
                out += "\",\"ts\":";
                AppendMicros(out, sample.SubmissionTicks);
                out += ",\"args\":{\"value\":";
                AppendUint(out, value);
                out += "}}";
            };
            appendCounter("DurationNanoseconds", sample.DurationNanoseconds);
            if (isFrame == true)
            {
                ++frameSampleCount;
            }
            else
            {
                ++passSampleCount;
                if (sample.Statistics.HasVertexInvocations == true)
                {
                    appendCounter("VertexInvocations", sample.Statistics.VertexInvocations);
                }
                if (sample.Statistics.HasFragmentInvocations == true)
                {
                    appendCounter("FragmentInvocations", sample.Statistics.FragmentInvocations);
                }
                if (sample.Statistics.HasPassingSamples == true)
                {
                    appendCounter("PassingSamples", sample.Statistics.PassingSamples);
                }
            }
            out += ",\n{\"pid\":2,\"tid\":1,\"ph\":\"i\",\"s\":\"t\",\"name\":\"GPU sample identity\",\"ts\":";
            AppendMicros(out, sample.SubmissionTicks);
            out += ",\"args\":{\"frameId\":";
            AppendUint(out, sample.FrameId);
            out += ",\"deviceSession\":";
            AppendUint(out, sample.DeviceSession);
            out += ",\"scopeIdentity\":";
            AppendUint(out, sample.ScopeIdentity);
            out += ",\"scopePassIndex\":";
            AppendUint(out, sample.ScopePassIndex);
            out += ",\"logicalPassCount\":";
            AppendUint(out, sample.LogicalPassCount);
            out += ",\"passName\":\"";
            AppendJsonEscaped(out, {sample.PassName.GetDataOrNull(), sample.PassName.GetSize()});
            out += "\",\"isCompute\":";
            out += sample.IsCompute == true ? "true" : "false";
            out += ",\"isRayTracing\":";
            out += sample.IsRayTracing == true ? "true" : "false";
            out += ",\"collectionNanoseconds\":";
            AppendUint(out, sample.CollectionTicks);
            AppendPassStatistics(out, sample);
            out += "}}";
        }
        if (AppendGpuExecutionSlices(out, samples, executionSummary) == false)
        {
            return false;
        }
    }
    out += "\n]";
    if (hasMemoryGauges == true)
    {
        AppendMemoryGaugeMetadata(out, seenDomains);
    }
    if (shouldIncludeCpu == true && hitchWindow.Options.FrameBudgetNanoseconds != 0)
    {
        AppendHitchCoverage(out, hitchWindow, traceHealth, firstCompleteBoundary, lastCompleteBoundary);
    }
    out += ",\"ludusGpuTiming\":{\"clockRelationship\":\"duration-only; ts attributes CPU submission, not GPU "
           "execution\",\"method\":\"device frame probe; optional physical pass timestamps\",\"sampleCount\":";
    AppendUint(out, samples.GetSize());
    out += ",\"frameSampleCount\":";
    AppendUint(out, frameSampleCount);
    out += ",\"passSampleCount\":";
    AppendUint(out, passSampleCount);
    out += ",\"passTimingSupported\":";
    out += coverage.IsPassTimingSupported == true ? "true" : "false";
    out += ",\"cpuScopesIncluded\":";
    out += shouldIncludeCpu == true ? "true" : "false";
    out += ",\"gpuRequested\":";
    out += coverage.IsGpuRequested == true || samples.IsEmpty() == false ? "true" : "false";
    out += ",\"eligibleFrames\":";
    AppendUint(out, coverage.EligibleFrames);
    out += ",\"invalidSamples\":";
    AppendUint(out, coverage.InvalidSamples);
    out += ",\"droppedSamples\":";
    AppendUint(out, coverage.DroppedSamples);
    out += ",\"unresolvedSamples\":";
    AppendUint(out, coverage.UnresolvedSamples);
    out += ",\"queryDroppedPasses\":";
    AppendUint(out, coverage.QueryDroppedPasses);
    out += ",\"unresolvedPassBatches\":";
    AppendUint(out, coverage.UnresolvedPassBatches);
    out += ",\"executionClock\":\"calibrated device-to-CPU mapping; each slice records clockUncertaintyNanoseconds\"";
    out += ",\"executionSliceCount\":";
    AppendUint(out, executionSummary.SliceCount);
    out += ",\"executionLaneCount\":";
    AppendUint(out, executionSummary.LaneCount);
    out += ",\"maxClockUncertaintyNanoseconds\":";
    AppendUint(out, executionSummary.MaxClockUncertaintyNanoseconds);
    out += "},\"displayTimeUnit\":\"ns\"}\n";

    Array<uint8> bytes;
    if (bytes.TryResize(out.size()) == false)
    {
        return false;
    }
    std::memcpy(bytes.GetData(), out.data(), out.size());
    outBytes = Move(bytes);
    return true;
}

bool ExportPerfettoTrace(std::string_view path) noexcept
{
    Array<uint8> bytes;
    if (SerializePerfettoTrace(bytes) == false)
    {
        return false;
    }
    std::FILE* fileOrNull = std::fopen(std::string(path).c_str(), "wb");
    if (fileOrNull == nullptr)
    {
        return false;
    }
    const usize written = std::fwrite(bytes.GetData(), 1, bytes.GetSize(), fileOrNull);
    const int closed = std::fclose(fileOrNull);
    return written == bytes.GetSize() && closed == 0;
}

} // namespace ludus::foundation::profiling
