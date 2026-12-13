// Two-process hosted surface tests on Metal (P5 of the play-in-viewport design,
// docs/architecture/editor-gui-systems.md, "Delivery stages"). The test process
// plays the editor: it owns the hosted-window endpoint and imports the game's
// IOSurfaces onto its own MTLDevice. The game is ludus_rhi_hosted_producer, an
// ordinary RHI application rendering into its hosted window.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/rhi/graphics_capture.h>
#include <ludus/graphics/rhi/hosted_capture.h>
#include <ludus/graphics/rhi/hosted_surface.h>
#include <ludus/graphics/rhi/native_interop.h>
#include <ludus/graphics/rhi/rhi.h>

#include "hosted_test_harness.h"
#include "hosted_test_protocol.h"

#import <Foundation/Foundation.h>
#import <Metal/MTLBlitCommandEncoder.h>
#import <Metal/MTLBuffer.h>
#import <Metal/MTLCommandBuffer.h>
#import <Metal/MTLCommandQueue.h>
#import <Metal/MTLDevice.h>
#import <Metal/MTLTexture.h>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
namespace hosted_test = ludus::graphics::rhi::hosted_test;

namespace
{
constexpr usize BYTES_PER_PIXEL = 4;
constexpr usize ROW_ALIGNMENT = 256;
constexpr usize RESIZE_ROUNDS = 5;

/// The editor's own Metal device, as Qt would own it.
struct ConsumerDevice final
{
    id<MTLDevice> Device = MTLCreateSystemDefaultDevice();
    id<MTLCommandQueue> Queue = [Device newCommandQueue];

    [[nodiscard]] rhi::NativeDeviceIdentity GetIdentity() const
    {
        rhi::NativeDeviceIdentity identity;
        identity.Api = rhi::Backend::Metal;
        identity.Device = rhi::NativeLogicalDevice((__bridge void*)Device);
        identity.CommandQueue = rhi::NativeCommandQueue((__bridge void*)Queue);
        return identity;
    }
};

/// Sample a frame on the consumer's device: copy its texture to a shared buffer.
StaticArray<uint8, BYTES_PER_PIXEL> ReadCenterPixel(const ConsumerDevice& consumer, const rhi::HostedFrame& frame)
{
    id<MTLTexture> texture = (__bridge id<MTLTexture>)frame.MetalTexture.GetObject();
    REQUIRE(texture != nil);
    REQUIRE(texture.width == frame.Width);
    REQUIRE(texture.height == frame.Height);
    REQUIRE(texture.pixelFormat == MTLPixelFormatRGBA8Unorm);
    const usize pitch = ((frame.Width * BYTES_PER_PIXEL) + ROW_ALIGNMENT - 1) / ROW_ALIGNMENT * ROW_ALIGNMENT;
    id<MTLBuffer> buffer = [consumer.Device newBufferWithLength:pitch * frame.Height
                                                        options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> command = [consumer.Queue commandBuffer];
    id<MTLBlitCommandEncoder> encoder = [command blitCommandEncoder];
    [encoder copyFromTexture:texture
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOrigin{0, 0, 0}
                      sourceSize:MTLSize{frame.Width, frame.Height, 1}
                        toBuffer:buffer
               destinationOffset:0
          destinationBytesPerRow:pitch
        destinationBytesPerImage:pitch * frame.Height];
    [encoder endEncoding];
    [command commit];
    // The frame may be released only after this sampling has completed.
    [command waitUntilCompleted];
    REQUIRE(command.status == MTLCommandBufferStatusCompleted);
    const uint8* bytes = static_cast<const uint8*>(buffer.contents);
    const usize offset = (frame.Height / 2 * pitch) + (frame.Width / 2 * BYTES_PER_PIXEL);
    StaticArray<uint8, BYTES_PER_PIXEL> pixel{};
    for (usize i = 0; i < BYTES_PER_PIXEL; ++i)
    {
        pixel[i] = bytes[offset + i];
    }
    return pixel;
}

void CheckTestColor(const StaticArray<uint8, BYTES_PER_PIXEL>& pixel)
{
    for (usize i = 0; i < BYTES_PER_PIXEL; ++i)
    {
        const int32 difference = static_cast<int32>(pixel[i]) - static_cast<int32>(hosted_test::HOSTED_TEST_BYTES[i]);
        CHECK(difference <= hosted_test::COLOR_TOLERANCE);
        CHECK(-difference <= hosted_test::COLOR_TOLERANCE);
    }
}

/// Longest wait for a capture to finish, including the trace's finalization.
constexpr uint64 CAPTURE_TIMEOUT_NANOSECONDS = 60'000 * hosted_test::NANOSECONDS_PER_MILLISECOND;
/// Capture deadline the editor's side sends, in milliseconds.
constexpr uint64 CAPTURE_DEADLINE_MILLISECONDS = 30'000;

/// The editor's capture root and one request directory in it, removed with their captures.
struct CaptureRoot final
{
    NSString* Path =
        [NSTemporaryDirectory() stringByAppendingPathComponent:[NSString stringWithFormat:@"ludus-hosted-capture-%@",
                                                                                          [NSUUID UUID].UUIDString]];
    ludus::platform::HostedCaptureDirectoryName Name{};
    NSString* RequestPath = nil;

    CaptureRoot()
    {
        NSMutableString* hex = [NSMutableString string];
        for (usize i = 0; i < Name.GetSize(); ++i)
        {
            Name[i] = static_cast<uint8>(0xA0 + i);
            [hex appendFormat:@"%02x", Name[i]];
        }
        RequestPath = [Path stringByAppendingPathComponent:hex];
        REQUIRE([[NSFileManager defaultManager] createDirectoryAtPath:RequestPath
                                          withIntermediateDirectories:YES
                                                           attributes:nil
                                                                error:nil] == YES);
    }
    ~CaptureRoot()
    {
        [[NSFileManager defaultManager] removeItemAtPath:Path error:nil];
    }
    CaptureRoot(const CaptureRoot&) = delete;
    CaptureRoot& operator=(const CaptureRoot&) = delete;
    CaptureRoot(CaptureRoot&&) = delete;
    CaptureRoot& operator=(CaptureRoot&&) = delete;
};

/// Pump until the endpoint receives a capture report, returning frames as they arrive so
/// the game keeps rendering. Records the Present sequences the consumer acquired.
bool TakeCaptureReport(hosted_test::HostedSession& inoutSession,
                       ludus::platform::HostedCaptureReport& outReport,
                       NSMutableSet<NSNumber*>* inoutSequences,
                       uint64 timeout = hosted_test::EVENT_TIMEOUT_NANOSECONDS)
{
    return inoutSession.PumpUntil(
        [&]() {
            rhi::HostedFrame frame;
            if (inoutSession.GetConsumer().AcquireFrame(frame) == rhi::HostedConsumerStatus::Ok)
            {
                [inoutSequences addObject:@(frame.Sequence)];
                REQUIRE(inoutSession.GetConsumer().ReleaseFrame(frame) == rhi::HostedConsumerStatus::Ok);
            }
            return inoutSession.GetEndpoint().TryTakeCaptureReport(outReport) == true;
        },
        timeout);
}

void RequireMetalDevice(const ConsumerDevice& consumer)
{
    if (consumer.Device == nil)
    {
        SKIP("No Metal adapter on this host");
    }
}
} // namespace

TEST_CASE("A hosted game's frame arrives in the editor with its known colour", "[rhi][hosted][macos][gpu]")
{
    const ConsumerDevice consumer;
    RequireMetalDevice(consumer);
    hosted_test::HostedSession session;
    session.Start(consumer.GetIdentity(), "render");

    rhi::HostedFrame frame;
    REQUIRE(session.TryAcquireNext(frame));
    CHECK(frame.Width == hosted_test::INITIAL_WIDTH);
    CHECK(frame.Height == hosted_test::INITIAL_HEIGHT);
    CHECK(frame.Generation == 1);
    CHECK(frame.MetalTexture.IsNull() == false);
    CheckTestColor(ReadCenterPixel(consumer, frame));
    // The compositor showed it: reported once, and only while held.
    CHECK(session.GetConsumer().PresentFrame(frame) == rhi::HostedConsumerStatus::Ok);
    CHECK(session.GetConsumer().PresentFrame(frame) == rhi::HostedConsumerStatus::InvalidState);
    CHECK(session.GetConsumer().ReleaseFrame(frame) == rhi::HostedConsumerStatus::Ok);
    CHECK(session.GetConsumer().ReleaseFrame(frame) == rhi::HostedConsumerStatus::InvalidState);
    CHECK(session.GetConsumer().PresentFrame(frame) == rhi::HostedConsumerStatus::InvalidState);

    // Later frames keep arriving once the image is returned.
    rhi::HostedFrame next;
    REQUIRE(session.TryAcquireNext(next));
    CHECK(next.Sequence > frame.Sequence);
    CHECK(session.GetConsumer().ReleaseFrame(next) == rhi::HostedConsumerStatus::Ok);

    hosted_test::ProducerStatistics statistics;
    session.Close(statistics);
    CHECK(statistics.ReadyFrames >= 2);
    CHECK(session.GetConsumer().GetRefusal() == rhi::HostedConsumerRefusal::None);
}

TEST_CASE("A hosted game skips frames while the editor holds every image, and resumes on release",
          "[rhi][hosted][macos][gpu]")
{
    const ConsumerDevice consumer;
    RequireMetalDevice(consumer);
    hosted_test::HostedSession session;
    session.Start(consumer.GetIdentity(), "render");

    StaticArray<rhi::HostedFrame, ludus::platform::HOSTED_SURFACE_IMAGE_COUNT> held{};
    StaticArray<bool, ludus::platform::HOSTED_SURFACE_IMAGE_COUNT> isImageHeld{};
    for (rhi::HostedFrame& frame : held)
    {
        REQUIRE(session.TryAcquireNext(frame));
        REQUIRE(frame.Image < isImageHeld.GetSize());
        // The game never reuses an image the editor still holds.
        CHECK_FALSE(isImageHeld[frame.Image]);
        isImageHeld[frame.Image] = true;
    }
    // Every image is held: the game cannot acquire one, so nothing new arrives.
    CHECK_FALSE(
        session.PumpUntil([&session]() { return session.GetConsumer().HasFrame(); }, hosted_test::QUIET_NANOSECONDS));

    // Returning one image lets the game render into exactly that image again.
    REQUIRE(session.GetConsumer().ReleaseFrame(held[1]) == rhi::HostedConsumerStatus::Ok);
    rhi::HostedFrame resumed;
    REQUIRE(session.TryAcquireNext(resumed));
    CHECK(resumed.Image == held[1].Image);
    CHECK(resumed.Sequence > held[2].Sequence);
    CheckTestColor(ReadCenterPixel(consumer, resumed));
    CHECK(session.GetConsumer().ReleaseFrame(resumed) == rhi::HostedConsumerStatus::Ok);
    CHECK(session.GetConsumer().ReleaseFrame(held[0]) == rhi::HostedConsumerStatus::Ok);
    CHECK(session.GetConsumer().ReleaseFrame(held[2]) == rhi::HostedConsumerStatus::Ok);

    hosted_test::ProducerStatistics statistics;
    session.Close(statistics);
    CHECK(statistics.SkippedFrames > 0);
    // Skipping never waits for the editor.
    CHECK(statistics.MaxSkippedNanoseconds < hosted_test::MAX_SKIPPED_NANOSECONDS);
}

TEST_CASE("Resizing a hosted game publishes new generations and retires the old ones", "[rhi][hosted][macos][gpu]")
{
    const ConsumerDevice consumer;
    RequireMetalDevice(consumer);
    hosted_test::HostedSession session;
    session.Start(consumer.GetIdentity(), "render");

    rhi::HostedFrame shown;
    REQUIRE(session.TryAcquireNext(shown));
    uint32 generation = shown.Generation;
    // More rounds than the game keeps generations alive: it must retire them to go on.
    for (usize round = 0; round < RESIZE_ROUNDS; ++round)
    {
        const uint32 width = 32 + static_cast<uint32>(round * 8);
        const uint32 height = 16 + static_cast<uint32>(round * 4);
        REQUIRE(session.GetEndpoint().SendResize(width, height, 1.0F) == ludus::platform::HostedEndpointStatus::Ok);
        // The editor keeps showing the old image until the new generation's first frame.
        rhi::HostedFrame next;
        REQUIRE(session.TryAcquireNext(next));
        while (next.Width != width)
        {
            REQUIRE(session.GetConsumer().ReleaseFrame(next) == rhi::HostedConsumerStatus::Ok);
            REQUIRE(session.TryAcquireNext(next));
        }
        CHECK(next.Height == height);
        CHECK(next.Generation > generation);
        CheckTestColor(ReadCenterPixel(consumer, next));
        CHECK(session.GetConsumer().GetImportedGenerationCount() == 2);
        REQUIRE(session.GetConsumer().ReleaseFrame(shown) == rhi::HostedConsumerStatus::Ok);
        // Once nothing of it is held, the old generation's imports are destroyed.
        CHECK(session.GetConsumer().GetImportedGenerationCount() == 1);
        shown = next;
        generation = next.Generation;
    }
    REQUIRE(session.GetConsumer().ReleaseFrame(shown) == rhi::HostedConsumerStatus::Ok);
    hosted_test::ProducerStatistics statistics;
    session.Close(statistics);
}

TEST_CASE("Frames released after the editor's queue return to the game once that queue finishes",
          "[rhi][hosted][macos][gpu]")
{
    const ConsumerDevice consumer;
    RequireMetalDevice(consumer);
    hosted_test::HostedSession session;
    session.Start(consumer.GetIdentity(), "render");
    rhi::HostedSurfaceConsumer& hosted = session.GetConsumer();

    rhi::HostedFrame frame;
    REQUIRE(session.TryAcquireNext(frame));
    // Sample the frame on the editor's queue without waiting, as Qt's frame does.
    id<MTLTexture> texture = (__bridge id<MTLTexture>)frame.MetalTexture.GetObject();
    const usize pitch = ((frame.Width * BYTES_PER_PIXEL) + ROW_ALIGNMENT - 1) / ROW_ALIGNMENT * ROW_ALIGNMENT;
    id<MTLBuffer> buffer = [consumer.Device newBufferWithLength:pitch * frame.Height
                                                        options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> sampling = [consumer.Queue commandBuffer];
    id<MTLBlitCommandEncoder> encoder = [sampling blitCommandEncoder];
    [encoder copyFromTexture:texture
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOrigin{0, 0, 0}
                      sourceSize:MTLSize{frame.Width, frame.Height, 1}
                        toBuffer:buffer
               destinationOffset:0
          destinationBytesPerRow:pitch
        destinationBytesPerImage:pitch * frame.Height];
    [encoder endEncoding];
    [sampling commit];
    REQUIRE(hosted.ReleaseFrameAfterQueue(frame) == rhi::HostedConsumerStatus::Ok);
    CHECK(hosted.GetQueuedReleaseCount() == 1);
    // A queued frame is still held, but it cannot be released or queued a second time.
    CHECK(hosted.ReleaseFrameAfterQueue(frame) == rhi::HostedConsumerStatus::InvalidState);
    CHECK(hosted.ReleaseFrame(frame) == rhi::HostedConsumerStatus::InvalidState);
    REQUIRE(session.PumpUntil([&hosted]() { return hosted.GetQueuedReleaseCount() == 0; }));
    // The marker completed after the sampling ahead of it on the same queue.
    CHECK(sampling.status == MTLCommandBufferStatusCompleted);
    const uint8* bytes = static_cast<const uint8*>(buffer.contents);
    const usize offset = (frame.Height / 2 * pitch) + (frame.Width / 2 * BYTES_PER_PIXEL);
    StaticArray<uint8, BYTES_PER_PIXEL> pixel{};
    for (usize i = 0; i < BYTES_PER_PIXEL; ++i)
    {
        pixel[i] = bytes[offset + i];
    }
    CheckTestColor(pixel);

    // Every returned image comes back: more frames than the ring holds keep arriving.
    rhi::HostedFrame previous = frame;
    for (usize i = 0; i < ludus::platform::HOSTED_SURFACE_IMAGE_COUNT * 2; ++i)
    {
        rhi::HostedFrame next;
        REQUIRE(session.TryAcquireNext(next));
        CHECK(next.Sequence > previous.Sequence);
        REQUIRE(hosted.ReleaseFrameAfterQueue(next) == rhi::HostedConsumerStatus::Ok);
        previous = next;
    }
    // Stopping with a queued release waits for its marker before destroying the imports.
    rhi::HostedFrame last;
    REQUIRE(session.TryAcquireNext(last));
    REQUIRE(hosted.ReleaseFrameAfterQueue(last) == rhi::HostedConsumerStatus::Ok);
    hosted_test::ProducerStatistics statistics;
    session.Close(statistics);
    CHECK(hosted.GetRefusal() == rhi::HostedConsumerRefusal::None);
}

TEST_CASE("The Metal consumer refuses images that are not IOSurface send rights", "[rhi][hosted][macos]")
{
    const ConsumerDevice consumer;
    RequireMetalDevice(consumer);
    hosted_test::HostedSession session;
    session.Start(consumer.GetIdentity(), "forged");
    REQUIRE(session.PumpUntil(
        [&session]() { return session.GetConsumer().GetRefusal() != rhi::HostedConsumerRefusal::None; }));
    CHECK(session.GetConsumer().GetRefusal() == rhi::HostedConsumerRefusal::UnsupportedHandle);
    CHECK(session.GetLastStatus() == rhi::HostedConsumerStatus::Refused);
    rhi::HostedFrame frame;
    CHECK(session.GetConsumer().AcquireFrame(frame) == rhi::HostedConsumerStatus::Refused);
    hosted_test::ProducerStatistics statistics;
    session.Close(statistics);
}

TEST_CASE("The hosted consumer validates its device and frames", "[rhi][hosted][macos]")
{
    ludus::platform::HostedWindowEndpoint endpoint;
    rhi::HostedSurfaceConsumer consumer;
    rhi::NativeDeviceIdentity identity;
    identity.Api = rhi::Backend::Metal;
    CHECK(consumer.Start(endpoint, identity) == rhi::HostedConsumerStatus::InvalidArgument);
    const ConsumerDevice device;
    RequireMetalDevice(device);
    identity = device.GetIdentity();
    identity.Api = rhi::Backend::Vulkan;
    CHECK(consumer.Start(endpoint, identity) == rhi::HostedConsumerStatus::InvalidArgument);
    CHECK(consumer.Pump() == rhi::HostedConsumerStatus::InvalidState);
    REQUIRE(consumer.Start(endpoint, device.GetIdentity()) == rhi::HostedConsumerStatus::Ok);
    CHECK(consumer.Start(endpoint, device.GetIdentity()) == rhi::HostedConsumerStatus::InvalidState);
    rhi::HostedFrame frame;
    CHECK(consumer.AcquireFrame(frame) == rhi::HostedConsumerStatus::Empty);
    CHECK(consumer.ReleaseFrame(frame) == rhi::HostedConsumerStatus::InvalidState);
    CHECK(consumer.PresentFrame(frame) == rhi::HostedConsumerStatus::InvalidState);
    CHECK(consumer.Pump() == rhi::HostedConsumerStatus::NotConnected);
}

TEST_CASE("A hosted game captures its own frame and names the Present that carried it",
          "[rhi][hosted][macos][gpu][graphics-capture]")
{
    const ConsumerDevice consumer;
    RequireMetalDevice(consumer);
    const CaptureRoot root;
    hosted_test::HostedSession session;
    session.Start(consumer.GetIdentity(), "capture", root.Path.UTF8String);
    NSMutableSet<NSNumber*>* sequences = [NSMutableSet set];

    // Query first: the game names its tool and whether a Capture would be admitted.
    ludus::platform::HostedCaptureRequest query;
    query.Kind = ludus::platform::HostedCaptureRequestKind::Query;
    query.Request = 1;
    REQUIRE(session.GetEndpoint().SendCaptureRequest(query) == ludus::platform::HostedEndpointStatus::Ok);
    ludus::platform::HostedCaptureReport report;
    REQUIRE(TakeCaptureReport(session, report, sequences));
    REQUIRE(report.Result == ludus::platform::HostedCaptureResult::Ok);
    CHECK(report.Kind == ludus::platform::HostedCaptureRequestKind::Query);
    CHECK(rhi::GetGraphicsCaptureTool(report.Tool) == rhi::GraphicsCaptureTool::Metal);
    CHECK(std::string_view(report.ProducerName.GetData()) == hosted_test::HOSTED_TEST_PRODUCER_NAME);
    if (report.Error != ludus::platform::HostedCaptureError::None)
    {
        // A host whose Metal capture layer cannot attach answers with the RHI's reason.
        SKIP("The game cannot capture on this host: error " << static_cast<int32>(report.Error));
    }

    ludus::platform::HostedCaptureRequest capture;
    capture.Kind = ludus::platform::HostedCaptureRequestKind::Capture;
    capture.Capture = 1;
    capture.Request = 2;
    capture.DeadlineMilliseconds = CAPTURE_DEADLINE_MILLISECONDS;
    capture.Directory = root.Name;
    REQUIRE(session.GetEndpoint().SendCaptureRequest(capture) == ludus::platform::HostedEndpointStatus::Ok);
    REQUIRE(TakeCaptureReport(session, report, sequences));
    CHECK(report.Request == 2);
    CHECK(report.Capture == 1);
    REQUIRE(rhi::GetGraphicsCaptureError(report.Error) == rhi::GraphicsCaptureError::None);
    // Progress follows until the capture is terminal.
    while (report.State != ludus::platform::HostedCaptureState::Complete &&
           report.State != ludus::platform::HostedCaptureState::Failed &&
           report.State != ludus::platform::HostedCaptureState::Cancelled)
    {
        REQUIRE(TakeCaptureReport(session, report, sequences, CAPTURE_TIMEOUT_NANOSECONDS));
        CHECK(report.Request == 0);
        CHECK(report.Capture == 1);
    }
    INFO("error " << static_cast<int32>(report.Error));
    REQUIRE(report.State == ludus::platform::HostedCaptureState::Complete);
    CHECK(report.IsManifestPublished);
    CHECK(report.CapturedFrame >= report.RequestedFrame);
    CHECK(report.HostedGeneration == 1);
    REQUIRE(report.HostedSequence != 0);
    // The captured frame is the Present the editor received with that sequence.
    REQUIRE(session.PumpUntil([&]() {
        rhi::HostedFrame frame;
        if (session.GetConsumer().AcquireFrame(frame) == rhi::HostedConsumerStatus::Ok)
        {
            [sequences addObject:@(frame.Sequence)];
            REQUIRE(session.GetConsumer().ReleaseFrame(frame) == rhi::HostedConsumerStatus::Ok);
        }
        return [sequences containsObject:@(report.HostedSequence)] == YES ||
               [[sequences valueForKeyPath:@"@max.self"] unsignedLongLongValue] > report.HostedSequence;
    }));

    // The game wrote into the editor's directory and named itself in the manifest.
    NSArray<NSString*>* entries = [[NSFileManager defaultManager] contentsOfDirectoryAtPath:root.RequestPath error:nil];
    NSString* manifestName = nil;
    for (NSString* entry in entries)
    {
        if ([entry hasSuffix:@".manifest.json"] == YES)
        {
            manifestName = entry;
        }
    }
    REQUIRE(manifestName != nil);
    NSString* manifest =
        [NSString stringWithContentsOfFile:[root.RequestPath stringByAppendingPathComponent:manifestName]
                                  encoding:NSUTF8StringEncoding
                                     error:nil];
    REQUIRE(manifest != nil);
    CHECK([manifest containsString:@"\"version\": 4"] == YES);
    CHECK([manifest containsString:@"\"targetRole\": \"HostedProducer\""] == YES);
    CHECK([manifest containsString:[NSString stringWithFormat:@"\"producerIdentity\": %llu",
                                                              session.GetEndpoint().GetPeerProcessId()]] == YES);
    CHECK([manifest containsString:[NSString stringWithFormat:@"\"hostedSequence\": %llu", report.HostedSequence]] ==
          YES);
    CHECK([manifest containsString:@"\"hostedGeneration\": 1"] == YES);
    // The game names the World it renders, as the editor names its own World.
    CHECK([manifest containsString:[NSString stringWithFormat:@"\"world\": \"%s\"",
                                                              hosted_test::HOSTED_TEST_WORLD.data()]] == YES);

    // A Cancel of the finished capture names no running one.
    ludus::platform::HostedCaptureRequest cancel;
    cancel.Kind = ludus::platform::HostedCaptureRequestKind::Cancel;
    cancel.Capture = 1;
    cancel.Request = 3;
    REQUIRE(session.GetEndpoint().SendCaptureRequest(cancel) == ludus::platform::HostedEndpointStatus::Ok);
    REQUIRE(TakeCaptureReport(session, report, sequences));
    CHECK(report.Result == ludus::platform::HostedCaptureResult::UnknownCapture);

    hosted_test::ProducerStatistics statistics;
    session.Close(statistics);
    CHECK(session.GetConsumer().GetRefusal() == rhi::HostedConsumerRefusal::None);
}
