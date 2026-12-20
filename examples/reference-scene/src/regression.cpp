#include "regression.hpp"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/version.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/measurement.h>

#include <cstring>
#include <string_view>

namespace regression
{
using namespace ludus::foundation;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
using Status = rhi::RasterStatus;

namespace
{
// Sample-private wire format, in prefix then top-left pixel order.
constexpr std::string_view MAGIC = "RT1AOV01";
constexpr usize HEADER_WORDS = 4; // Backend, driver version, software known, software.
constexpr usize RGB_CHANNELS = 3;
constexpr usize RGB_PLANES = 4;
constexpr usize RECORD_BYTES = sizeof(uint32) + RGB_PLANES * RGB_CHANNELS * sizeof(float32);
constexpr usize MAX_RECORDS = usize{64} * 64 * 32; // Dense Staircase2 qualification size.

bool WriteIdentity(rhi::DeviceHandle device,
                   filesystem::WriteDirectory& inoutDirectory,
                   BorrowedView<uint8> outHeader) noexcept
{
    rhi::DeviceInfo info;
    rhi::MeasurementAdapter adapter;
    if (rhi::GetDeviceInfo(device, info) != rhi::DeviceStatus::Ready ||
        rhi::GetMeasurementAdapter(device, adapter) != Status::Ready)
    {
        return false;
    }
    const auto publish = [&inoutDirectory](std::string_view name, std::string_view value) noexcept {
        return inoutDirectory.Publish(name, {reinterpret_cast<const uint8*>(value.data()), value.size()})
            .Outcome.Succeeded();
    };
    std::memcpy(outHeader.GetDataOrNull(), MAGIC.data(), MAGIC.size());
    const StaticArray<uint32, HEADER_WORDS> words = {
        static_cast<uint32>(info.Startup.SelectedBackend),
        adapter.DriverVersion,
        static_cast<uint32>(adapter.SoftwareKnown),
        static_cast<uint32>(adapter.Software),
    };
    usize offset = MAGIC.size();
    for (const uint32 word : words)
    {
        if (TryWriteLittleEndian(word, {outHeader.GetDataOrNull() + offset, sizeof(word)}) == false)
        {
            return false;
        }
        offset += sizeof(word);
    }
    return publish("adapter-name.txt", adapter.Name) == true && publish("sdk-revision.txt", git_revision()) == true;
}

bool WritePrefix(const rr::Renderer& renderer,
                 rr::ReferenceCapture capture,
                 uint32 samples,
                 Array<rr::ReferencePixel>& outPixels,
                 BorrowedView<uint8> outBytes) noexcept
{
    if (renderer.CopyReferencePixels(capture, outPixels.GetData(), outPixels.GetSize()) != Status::Ready)
    {
        return false;
    }
    usize offset = 0;
    const auto append = [outBytes, &offset](uint32 word) noexcept {
        const bool isWritten = TryWriteLittleEndian(word, {outBytes.GetDataOrNull() + offset, sizeof(word)});
        offset += sizeof(word);
        return isWritten;
    };
    const auto writeChannel = [&append](float32 value) noexcept {
        uint32 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        return append(bits);
    };
    const auto writeRgb = [&writeChannel](math::Vector3 value) noexcept {
        return writeChannel(value.X) == true && writeChannel(value.Y) == true && writeChannel(value.Z) == true;
    };
    for (const rr::ReferencePixel& pixel : outPixels)
    {
        if (pixel.Samples != samples || append(pixel.Samples) == false || writeRgb(pixel.Emission) == false ||
            writeRgb(pixel.Direct) == false || writeRgb(pixel.Indirect) == false || writeRgb(pixel.Radiance) == false)
        {
            return false;
        }
    }
    return offset == outBytes.GetSize();
}
} // namespace

bool RecordPrefixes(rr::Renderer& inoutRenderer,
                    rr::Snapshot snapshot,
                    rr::ReferenceCapture capture,
                    rr::ReferenceCaptureDescription description,
                    rhi::DeviceHandle device,
                    rhi::SurfaceHandle surface,
                    uint64 timeoutSeconds,
                    filesystem::WriteDirectory& inoutDirectory) noexcept
{
    constexpr usize HEADER_BYTES = MAGIC.size() + HEADER_WORDS * sizeof(uint32);
    const usize count = usize(description.Width) * description.Height;
    const uint32 target = description.TargetSamples;
    Array<rr::ReferencePixel> pixels;
    Array<uint8> bytes;
    if (count > MAX_RECORDS / target || pixels.TryResize(count) == false ||
        bytes.TryResize(HEADER_BYTES + count * target * RECORD_BYTES) == false ||
        WriteIdentity(device, inoutDirectory, {bytes.GetData(), HEADER_BYTES}) == false)
    {
        return false;
    }
    const uint64 started = time::NowTicks();
    for (uint32 samples = 1; samples <= target; ++samples)
    {
        description.TargetSamples = samples;
        Status status = inoutRenderer.UpdateReferenceCapture(capture, snapshot, description);
        while (status == Status::Pending && time::NowTicks() - started < timeoutSeconds * time::NANOSECONDS_PER_SECOND)
        {
            status = inoutRenderer.AdvanceReferenceCapture(capture, surface);
            if (status == Status::Pending)
            {
                threading::YieldThread();
            }
        }
        const usize offset = HEADER_BYTES + (samples - 1) * count * RECORD_BYTES;
        if (status != Status::Ready ||
            WritePrefix(inoutRenderer, capture, samples, pixels, {bytes.GetData() + offset, count * RECORD_BYTES}) ==
                false)
        {
            return false;
        }
    }
    return inoutDirectory.Publish("prefixes.bin", {bytes.GetData(), bytes.GetSize()}).Outcome.Succeeded();
}
} // namespace regression
