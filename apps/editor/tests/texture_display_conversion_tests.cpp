#include "internal/texture_comparison.h"
#include "internal/texture_display_conversion.h"
#include "internal/viewport_frame_pump.h"

#include <ludus/foundation/base/types.h>

#include <QColor>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QObject>
#include <QPointer>
#include <QSemaphore>
#include <QSignalSpy>
#include <QThread>
#include <QTimer>

#include <atomic>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::editor;
using namespace ludus::foundation;

namespace
{
constexpr int32 WAIT_MILLISECONDS = 5000;
constexpr uint32 POLL_MICROSECONDS = 200;

// The first call deliberately ignores cancellation until released. This proves
// that owner cancellation/destruction never waits even for an unresponsive worker.
struct ConversionGate final
{
    QSemaphore Started;
    QSemaphore Continue;
    QThread* OwnerThread = QThread::currentThread();
    std::atomic<uint32> Calls{0};
    std::atomic<uint32> Active{0};
    std::atomic<bool> IsWorkerThread{true};
    std::atomic<QThread*> FirstWorkerOrNull{nullptr};
    std::atomic<bool> HasReusedWorker{false};
    bool HasRequested = false;

    ~ConversionGate()
    {
        Continue.release();
        while (HasRequested == true && (Calls.load() == 0 || Active.load() != 0))
        {
            QThread::usleep(POLL_MICROSECONDS);
        }
    }
};

QImage ConvertGated(const InspectedTexture& texture,
                    const TextureDisplaySettings& settings,
                    TextureValueRange& outRange,
                    const TextureConversionCancellation& cancellation,
                    void* contextOrNull)
{
    if (contextOrNull == nullptr)
    {
        return {};
    }
    ConversionGate& gate = *static_cast<ConversionGate*>(contextOrNull);
    gate.Active.fetch_add(1);
    const uint32 call = gate.Calls.fetch_add(1);
    gate.IsWorkerThread.store(QThread::currentThread() != gate.OwnerThread);
    if (call == 0)
    {
        gate.FirstWorkerOrNull.store(QThread::currentThread());
        gate.Started.release();
        gate.Continue.acquire();
    }
    else
    {
        gate.HasReusedWorker.store(QThread::currentThread() == gate.FirstWorkerOrNull.load());
    }
    QImage image = MakeDisplayImage(texture, settings, outRange, &cancellation);
    gate.Active.fetch_sub(1);
    return image;
}

InspectedTexture MakeTexture(uint8 red, uint8 green)
{
    InspectedTexture texture;
    texture.Width = 1;
    texture.Height = 1;
    texture.Bytes.append(static_cast<char>(red));
    texture.Bytes.append(static_cast<char>(green));
    texture.Bytes.append(static_cast<char>(0));
    texture.Bytes.append(static_cast<char>(255));
    return texture;
}

template <typename Predicate>
bool WaitUntil(Predicate predicate)
{
    QElapsedTimer timer;
    timer.start();
    while (predicate() == false && timer.elapsed() < WAIT_MILLISECONDS)
    {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QThread::usleep(POLL_MICROSECONDS);
    }
    return predicate();
}
} // namespace

TEST_CASE("Frozen texture compares raw linear values and refuses incompatible frames",
          "[editor][texture-viewer][comparison]")
{
    TextureSnapshot live;
    live.Origin.Name = QStringLiteral("Main/left/result");
    live.Origin.HasExactNames = true;
    live.Origin.HasCamera = true;
    live.Origin.Generation = 1;
    live.Origin.Transfer = TextureTransfer::Linear;
    live.Texture = MakeTexture(0, 255);
    live.Settings.Channel = TextureChannel::Green;
    live.Image = MakeDisplayImage(live.Texture, live.Settings, live.Range);
    TextureSnapshot frozen;
    REQUIRE(FreezeTexture(live, frozen) == true);
    live.Origin.Name = QStringLiteral("Main/right/result");
    live.Origin.Generation = 2;
    live.Texture = MakeTexture(255, 0);
    live.Settings.Channel = TextureChannel::Red;
    live.Image = MakeDisplayImage(live.Texture, live.Settings, live.Range);
    CHECK(live.Image == frozen.Image);
    CHECK(DescribeTextureDifference(live, frozen, 0, 0) == QStringLiteral("Linear RGBA (live − frozen)  1  -1  0  0"));
    CHECK(DescribeTextureSnapshot(frozen).contains(QStringLiteral("Main/left/result")) == true);
    CHECK(frozen.Settings.Channel == TextureChannel::Green);
    live.Origin.Transfer = TextureTransfer::Display;
    CHECK(DescribeTextureMismatch(live, frozen).contains(QStringLiteral("linear")) == true);
    live.Origin.Transfer = TextureTransfer::Linear;
    live.Origin.CameraPositionWorld.X = 1;
    CHECK(DescribeTextureMismatch(live, frozen).contains(QStringLiteral("camera")) == true);
    live.Origin.CameraPositionWorld.X = 0;
    live.Origin.IsAccumulationComplete = true;
    CHECK(DescribeTextureMismatch(live, frozen).contains(QStringLiteral("histories")) == true);
    live.Origin.IsAccumulationComplete = false;
    live.Origin.Samples = 1;
    CHECK(DescribeTextureMismatch(live, frozen).contains(QStringLiteral("histories")) == true);
    frozen.Origin.Samples = 1;
    CHECK(DescribeTextureMismatch(live, frozen).contains(QStringLiteral("histories")) == true);
    live.Origin.HasExactNames = false;
    CHECK(DescribeTextureMismatch(live, frozen).contains(QStringLiteral("unverified")) == true);
    live.Texture.Width = 2;
    CHECK(DescribeTextureMismatch(live, frozen).contains(QStringLiteral("extents")) == true);
    CHECK(FreezeTexture(live, frozen) == false);
    CHECK(frozen.Texture.Bytes == MakeTexture(0, 255).Bytes);
}

TEST_CASE("Frozen HDR probes preserve non-finite channels before exposure", "[editor][texture-viewer][comparison]")
{
    TextureSnapshot live;
    live.Origin.Transfer = TextureTransfer::Linear;
    live.Origin.HasExactNames = true;
    live.Origin.HasCamera = true;
    live.Texture.Encoding = TexelEncoding::Rgba16Float;
    live.Texture.Width = 1;
    live.Texture.Height = 1;
    // Red 1, green +infinity, blue NaN and alpha 1 in little-endian binary16.
    live.Texture.Bytes = QByteArray::fromHex("003c007c007e003c");
    live.Settings.Channel = TextureChannel::Red;
    live.Settings.ExposureStops = -1;
    live.Image = MakeDisplayImage(live.Texture, live.Settings, live.Range);
    TextureSnapshot frozen;
    REQUIRE(FreezeTexture(live, frozen) == true);
    live.Settings.ExposureStops = 1;
    live.Image = MakeDisplayImage(live.Texture, live.Settings, live.Range);
    CHECK(live.Image != frozen.Image);
    CHECK(DescribeTextureDifference(live, frozen, 0, 0).endsWith(QStringLiteral("0  non-finite  non-finite  0")) ==
          true);
    CHECK(DescribeTextureSnapshot(frozen).contains(QStringLiteral("-1 stops")) == true);
}

TEST_CASE("Inspection reserves readback and worker scratch before freezing", "[editor][texture-viewer][comparison]")
{
    CHECK(CanInspectTexture(3840, 2160) == true);
    CHECK(CanInspectTexture(16384, 16384) == false);
    CHECK(CanInspectTexture(0xFFFFFFFFU, 0xFFFFFFFFU) == false);
    CHECK(CanInspectTexture(0, 1) == false);
    TextureSnapshot live;
    live.Texture = MakeTexture(255, 0);
    live.Image = MakeDisplayImage(live.Texture, live.Settings, live.Range);
    TextureSnapshot frozen;
    REQUIRE(FreezeTexture(live, frozen) == true);
    live.Texture.Width = 4096;
    live.Texture.Height = 3072;
    REQUIRE(CanInspectTexture(live.Texture.Width, live.Texture.Height) == true);
    live.Texture.Bytes.resize(
        static_cast<qsizetype>(live.Texture.Width * live.Texture.Height * GetTexelBytes(live.Texture.Encoding)));
    live.Image = QImage(static_cast<int32>(live.Texture.Width),
                        static_cast<int32>(live.Texture.Height),
                        QImage::Format_RGBA8888);
    REQUIRE(live.Image.isNull() == false);
    REQUIRE(live.Texture.IsValid() == true);
    CHECK(FreezeTexture(live, frozen) == false);
    CHECK(frozen.Texture.Bytes == MakeTexture(255, 0).Bytes);
    CHECK(live.Image.isNull() == false);
}

TEST_CASE("Texture conversion runs off the GUI thread and coalesces to the latest snapshot and controls",
          "[editor][texture-viewer][conversion-worker]")
{
    ConversionGate gate;
    QObject owner;
    TextureDisplayConversion* conversion = new TextureDisplayConversion(&owner, ConvertGated, &gate);
    QSignalSpy completed(conversion, &TextureDisplayConversion::Completed);
    conversion->Request(MakeTexture(255, 0), {});
    gate.HasRequested = conversion->IsBusy();
    REQUIRE(gate.Started.tryAcquire(1, WAIT_MILLISECONDS) == true);
    CHECK(gate.IsWorkerThread.load() == true);
    CHECK(completed.count() == 0);

    bool hasServicedGui = false;
    QTimer::singleShot(0, conversion, [&]() { hasServicedGui = true; });
    QCoreApplication::processEvents();
    CHECK(hasServicedGui == true);
    CHECK(conversion->IsBusy() == true);
    ViewportFramePump pump;
    QSignalSpy serviced(&pump, &ViewportFramePump::WorkRequested);
    pump.Start();
    pump.Wake();
    REQUIRE(WaitUntil([&]() { return serviced.count() > 0; }) == true);
    CHECK(conversion->IsBusy() == true);
    pump.Stop();
    conversion->Request(MakeTexture(100, 0), {});
    TextureDisplaySettings settings;
    settings.Channel = TextureChannel::Green;
    conversion->Request(MakeTexture(0, 255), settings);
    gate.Continue.release();
    REQUIRE(WaitUntil([&]() { return conversion->IsBusy() == false; }) == true);
    REQUIRE(completed.count() == 1);
    CHECK(gate.Calls.load() == 2);
    CHECK(gate.HasReusedWorker.load() == true);
    CHECK(conversion->GetResult().Image.pixelColor(0, 0) == QColor(255, 255, 255));
    CHECK(conversion->GetResult().Texture.Bytes == MakeTexture(0, 255).Bytes);
    CHECK(conversion->GetResult().Settings.Channel == TextureChannel::Green);
    CHECK(conversion->GetResult().WorkMilliseconds > 0);
    CHECK(conversion->GetResult().ElapsedMilliseconds >= conversion->GetResult().WorkMilliseconds);
    // A later control/snapshot request also reuses the sleeping worker after it became idle.
    conversion->Request(MakeTexture(100, 0), {});
    REQUIRE(WaitUntil([&]() { return conversion->IsBusy() == false; }) == true);
    CHECK(completed.count() == 2);
    CHECK(gate.Calls.load() == 3);
    CHECK(gate.HasReusedWorker.load() == true);
    CHECK(conversion->GetResult().Image.pixelColor(0, 0) == QColor(100, 0, 0));
    const QPointer<QThread> worker(gate.FirstWorkerOrNull.load());
    delete conversion;
    REQUIRE(WaitUntil([&]() { return worker.isNull() == true; }) == true);
}

TEST_CASE("Cancelled texture conversions cannot publish and destroying an owner never joins",
          "[editor][texture-viewer][conversion-worker]")
{
    ConversionGate gate;
    QObject owner;
    TextureDisplayConversion* conversion = new TextureDisplayConversion(&owner, ConvertGated, &gate);
    QSignalSpy completed(conversion, &TextureDisplayConversion::Completed);
    conversion->Request(MakeTexture(255, 0), {});
    gate.HasRequested = conversion->IsBusy();
    REQUIRE(gate.Started.tryAcquire(1, WAIT_MILLISECONDS) == true);
    const QPointer<QThread> worker(gate.FirstWorkerOrNull.load());
    conversion->Request(MakeTexture(0, 255), {});
    conversion->Cancel();
    CHECK(completed.count() == 0);
    SECTION("cancelled work retires without publication")
    {
        gate.Continue.release();
        REQUIRE(WaitUntil([&]() { return conversion->IsBusy() == false; }) == true);
        CHECK(completed.count() == 0);
        CHECK(conversion->GetResult().Image.isNull() == true);
        delete conversion;
    }
    SECTION("destruction leaves a blocked worker with its own inputs")
    {
        delete conversion;
        CHECK(gate.Active.load() == 1);
        gate.Continue.release();
        REQUIRE(WaitUntil([&]() { return gate.Active.load() == 0; }) == true);
    }
    REQUIRE(WaitUntil([&]() { return worker.isNull() == true; }) == true);
    CHECK(gate.Calls.load() == 1);
}

TEST_CASE("Texture conversion cancellation preserves range output for both passes",
          "[editor][texture-viewer][conversion-worker]")
{
    TextureConversionCancellation cancellation;
    cancellation.Cancel();
    TextureDisplaySettings settings;
    settings.Range = TextureRangeMode::Automatic;
    TextureValueRange range{ .Minimum = 2, .Maximum = 3, .HasValues = true };
    CHECK(MakeDisplayImage(MakeTexture(0, 255), settings, range, &cancellation).isNull() == true);
    CHECK(range.Minimum == 2);
    CHECK(range.Maximum == 3);
    CHECK(range.HasValues == true);
    CHECK(FindValueRange(MakeTexture(0, 255), TextureChannel::Green, true, &cancellation).HasValues == false);
}

TEST_CASE("A texture conversion completion may destroy its owner synchronously",
          "[editor][texture-viewer][conversion-worker]")
{
    ConversionGate gate;
    QObject owner;
    TextureDisplayConversion* conversionOrNull = new TextureDisplayConversion(&owner, ConvertGated, &gate);
    QObject::connect(conversionOrNull, &TextureDisplayConversion::Completed, &owner, [&]() {
        delete conversionOrNull;
        conversionOrNull = nullptr;
    });
    conversionOrNull->Request(MakeTexture(0, 255), {});
    gate.HasRequested = conversionOrNull->IsBusy();
    REQUIRE(gate.Started.tryAcquire(1, WAIT_MILLISECONDS) == true);
    const QPointer<QThread> worker(gate.FirstWorkerOrNull.load());
    gate.Continue.release();
    REQUIRE(WaitUntil([&]() { return conversionOrNull == nullptr; }) == true);
    REQUIRE(WaitUntil([&]() { return worker.isNull() == true; }) == true);
}
