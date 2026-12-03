// Installed SDK startup boundary. The native fixture additionally launches GameHost and counts actual updates.
#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/config/config.hpp>
#include <ludus/foundation/config/json.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>
#include <ludus/foundation/memory/allocation_statistics.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/runtime/configuration/host_options.hpp>

#include <cstdio>
#include <span>
#include <string_view>

namespace
{
using namespace ludus::foundation;
using namespace ludus::foundation::config;
namespace host = ludus::runtime::configuration;

bool ReadSetting(const Context& settings, std::string_view name, Explanation& outExplanation) noexcept
{
    Binding binding;
    return settings.Bind(name, binding) == Status::Ok && settings.Explain(binding, outExplanation) == Status::Ok &&
           outExplanation.IsDefault == false && outExplanation.Pending == false;
}

void WriteOrigin(parsing::JsonWriter& inoutWriter, const Explanation& value) noexcept
{
    inoutWriter.Raw("{\"rank\":");
    inoutWriter.String(LayerName(value.Winner));
    inoutWriter.Raw(",\"source\":");
    inoutWriter.String(value.From.Source.GetView());
    inoutWriter.Raw("}");
}

void* AllocateSystemStorage(void*, usize bytes, usize alignment) noexcept
{
    return GetSystemAllocationDomain().TryAllocate(bytes, alignment);
}

void FreeSystemStorage(void*, void* allocation, usize bytes, usize alignment) noexcept
{
    GetSystemAllocationDomain().Free(allocation, bytes, alignment);
}

bool ObserveStartup(BorrowedView<const char> input, parsing::JsonWriter& inoutWriter) noexcept
{
    const AllocationDomain domain(nullptr, AllocateSystemStorage, FreeSystemStorage);
    {
        Context settings;
        Diagnostic error;
        const uint64 beforeInitialize = time::NowTicks();
        const Status initialized = settings.Initialize(host::HostSchema(), domain, error);
        const uint64 afterInitialize = time::NowTicks();
        if (initialized != Status::Ok)
        {
            return false;
        }

        const AllocationStatistics retained = GetAllocationStatistics(domain);
        StartupDiagnostic rejected;
        const uint64 beforeLoad = time::NowTicks();
        const Status loaded = LoadStartupJson(settings, input, host::HOST_SCHEMA, domain, rejected);
        const uint64 afterLoad = time::NowTicks();
        if (loaded != Status::Ok)
        {
            inoutWriter.Raw("{\"status\":");
            inoutWriter.String(StatusName(loaded));
            inoutWriter.Raw(",\"rank\":");
            inoutWriter.String(rejected.HasLayer == true ? LayerName(rejected.FailedLayer) : std::string_view{});
            inoutWriter.Raw(",\"key\":");
            inoutWriter.String(rejected.Detail.Key.GetView());
            inoutWriter.Raw("}");
        }
        else
        {
            host::HostOptions options;
            Explanation frames;
            Explanation headless;
            if (settings.SealStartup() != Status::Ok || host::ReadHostOptions(settings, options) != Status::Ok ||
                ReadSetting(settings, "host.max_frames", frames) == false ||
                ReadSetting(settings, "host.headless", headless) == false)
            {
                return false;
            }
            const AllocationStatistics loadedStorage = GetAllocationStatistics(domain);
            if (loadedStorage.LiveRequestedBytes != retained.LiveRequestedBytes ||
                loadedStorage.LiveBlocks != retained.LiveBlocks || loadedStorage.Validity != AccountingValidity::Valid)
            {
                return false;
            }
            inoutWriter.Raw("{\"frames\":");
            inoutWriter.Integer(options.MaxFrames);
            inoutWriter.Raw(",\"frame_origin\":");
            WriteOrigin(inoutWriter, frames);
            inoutWriter.Raw(",\"headless\":");
            inoutWriter.Boolean(options.Headless);
            inoutWriter.Raw(",\"headless_origin\":");
            WriteOrigin(inoutWriter, headless);
            inoutWriter.Raw(",\"initialize_ns\":");
            inoutWriter.Integer(afterInitialize - beforeInitialize);
            inoutWriter.Raw(",\"startup_load_ns\":");
            inoutWriter.Integer(afterLoad - beforeLoad);
            inoutWriter.Raw(",\"context_bytes\":");
            inoutWriter.Integer(retained.LiveRequestedBytes);
            inoutWriter.Raw(",\"context_blocks\":");
            inoutWriter.Integer(retained.LiveBlocks);
            inoutWriter.Raw(",\"peak_requested_bytes\":");
            inoutWriter.Integer(loadedStorage.PeakRequestedBytes);
            inoutWriter.Raw("}");
        }
    }
    const AllocationStatistics released = GetAllocationStatistics(domain);
    return released.LiveRequestedBytes == 0 && released.LiveBlocks == 0;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    if (argumentCount != 2)
    {
        return 1;
    }
    const std::string_view input{arguments[1]};
    constexpr usize REPORT_BYTES = 1024;
    uint8 storage[REPORT_BYTES];
    parsing::JsonWriter writer(storage);
    std::span<const uint8> output;
    if (ObserveStartup({input.data(), input.size()}, writer) == false ||
        writer.Finish(output) != parsing::ParseStatus::Ok)
    {
        return 1;
    }
    return std::fwrite(output.data(), 1, output.size(), stdout) == output.size() ? 0 : 1;
}
