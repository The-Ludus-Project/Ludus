#include "capture_fixture.h"
#include "png_encoder.h"

#include <ludus/content/render_graph_format/capture.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/strings/string.hpp>
#include <ludus/runtime/sequence_capture/runner.hpp>

#include "test_files.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <string>

using namespace ludus::runtime::sequence_capture;
using namespace ludus::runtime::sequence_capture::test;
namespace foundation = ludus::foundation;
namespace parsing = ludus::foundation::parsing;
namespace test_support = ludus::test_support;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

namespace
{
constexpr uint32 WIDTH = 16;
constexpr uint32 HEIGHT = 9;
constexpr uint64 FRAME_COUNT = 96;
constexpr uint8 OPAQUE = 255;
/// Service calls that a complete run may need with the largest injected delay.
constexpr usize MAX_SERVICE_CALLS = 100000;
constexpr usize PNG_SIGNATURE_BYTES = 8;
constexpr usize CHUNK_HEADER_BYTES = 8;
constexpr usize CHUNK_OVERHEAD_BYTES = 12;
constexpr usize ZLIB_HEADER_BYTES = 2;
constexpr usize STORED_HEADER_BYTES = 5;

/// Deterministic producer with injected delay and failure. Each pixel encodes its ordinal
/// (red), camera binding (green) and column (blue), so a misplaced frame is visible.
class FakeRenderer final : public SequenceFrameRenderer
{
public:
    uint32 DelayPolls = 0;
    uint64 ShortOrdinal = ~uint64{0};
    uint64 StaleOrdinal = ~uint64{0};
    foundation::Array<uint8> Linear;
    foundation::Array<SequenceCaptureFrame> Samples;
    uint64 FailingOrdinal = ~uint64{0};
    SequenceCaptureStatus FailureStatus = SequenceCaptureStatus::ReadbackFailed;
    foundation::Array<uint64> Begun;
    ludus::content::Digest LastOverrides{};
    usize OverrideCount = 0;
    usize AbandonCount = 0;
    bool WasBegunWhileBusy = false;

    // The SequenceFrameRenderer interface fixes the order of width and height.
    SequenceCaptureStatus
    Begin(const SequenceCaptureFrame& frame,
          foundation::BorrowedView<const ludus::gameplay::sequencer::SequenceTargetOverride> overrides,
          uint32 width, // NOLINT(bugprone-easily-swappable-parameters)
          uint32 height) noexcept override
    {
        WasBegunWhileBusy = WasBegunWhileBusy == true || mIsBusy == true;
        (void)Begun.TryAdd(frame.Ordinal);
        LastOverrides = ludus::runtime::sequence_capture::HashSequenceOverrides(overrides);
        OverrideCount = overrides.GetSize();
        mFrame = frame;
        (void)Samples.TryAdd(frame);
        mWidth = width;
        mHeight = height;
        mPolls = 0;
        mIsBusy = true;
        return SequenceCaptureStatus::Success;
    }

    SequenceCaptureStatus Poll(SequenceFrameImage& outImage) noexcept override
    {
        if (mIsBusy == false)
        {
            return SequenceCaptureStatus::InvalidState;
        }
        if (mPolls < DelayPolls)
        {
            ++mPolls;
            return SequenceCaptureStatus::Pending;
        }
        mIsBusy = false;
        if (mFrame.Ordinal == FailingOrdinal)
        {
            return FailureStatus;
        }
        if (mPixels.TryResize(static_cast<usize>(mWidth) * mHeight * SEQUENCE_CAPTURE_PIXEL_BYTES) == false)
        {
            return SequenceCaptureStatus::OutOfMemory;
        }
        for (usize pixel = 0; pixel < static_cast<usize>(mWidth) * mHeight; ++pixel)
        {
            uint8* rgba = mPixels.GetData() + pixel * SEQUENCE_CAPTURE_PIXEL_BYTES;
            rgba[0] = static_cast<uint8>(mFrame.Ordinal);
            rgba[1] = static_cast<uint8>(mFrame.CameraBindingId);
            rgba[2] = static_cast<uint8>(pixel % mWidth);
            rgba[3] = OPAQUE;
        }
        outImage =
        {
            .Pixels = {mPixels.GetData(), mPixels.GetSize()},
            .RowPitch = static_cast<usize>(mWidth) * SEQUENCE_CAPTURE_PIXEL_BYTES,
            .Width = mWidth,
            .Height = mHeight,
        };
        if (mFrame.Samples != 0)
        {
            namespace format = ludus::content::render_graph_format;
            if (Linear.TryResize(format::CAPTURE_HEADER_BYTES + usize{mWidth} * mHeight * format::CAPTURE_PIXEL_BYTES,
                                 0) == false)
            {
                return SequenceCaptureStatus::OutOfMemory;
            }
            for (usize index = 0; index < format::CAPTURE_MAGIC_BYTES; ++index)
            {
                Linear[index] = static_cast<uint8>(format::CAPTURE_MAGIC[index]);
            }
            const auto write = [this](usize offset, uint32 value) {
                (void)foundation::TryWriteLittleEndian(value, {Linear.GetData() + offset, sizeof(value)});
            };
            const uint32 count = mFrame.Samples + 1;
            write(format::CAPTURE_VERSION_OFFSET, format::CAPTURE_VERSION);
            write(format::CAPTURE_HEADER_SIZE_OFFSET, format::CAPTURE_HEADER_BYTES);
            write(format::CAPTURE_PIXEL_SIZE_OFFSET, format::CAPTURE_PIXEL_BYTES);
            write(format::CAPTURE_WIDTH_OFFSET, mWidth);
            write(format::CAPTURE_HEIGHT_OFFSET, mHeight);
            write(format::CAPTURE_TARGET_SAMPLES_OFFSET, count);
            write(format::CAPTURE_SUBMITTED_SAMPLES_OFFSET, count);
            const uint64 revision = mFrame.Ordinal == StaleOrdinal ? 0 : mFrame.SamplingRevision;
            (void)foundation::TryWriteLittleEndian(
                revision,
                {Linear.GetData() + format::CAPTURE_SCENE_REVISION_OFFSET, sizeof(revision)});
            for (usize end = format::CAPTURE_HEADER_BYTES + format::CAPTURE_PIXEL_BYTES; end <= Linear.GetSize();
                 end += format::CAPTURE_PIXEL_BYTES)
            {
                write(end - sizeof(uint32),
                      end == Linear.GetSize() && mFrame.Ordinal == ShortOrdinal ? count - 1 : count);
            }
            outImage.Linear = {Linear.GetData(), Linear.GetSize()};
            outImage.Warmup = 1;
        }
        return SequenceCaptureStatus::Success;
    }

    void Abandon() noexcept override
    {
        ++AbandonCount;
        mIsBusy = false;
    }

private:
    SequenceCaptureFrame mFrame{};
    foundation::Array<uint8> mPixels;
    uint32 mWidth = 0;
    uint32 mHeight = 0;
    uint32 mPolls = 0;
    bool mIsBusy = false;
};

struct ScratchDirectory final
{
    foundation::String Path;
    ScratchDirectory()
    {
        REQUIRE(test_support::CreateScratchDirectory("ludus-sequence-capture", Path) == true);
    }
    ~ScratchDirectory()
    {
        (void)test_support::RemoveTree(Path.GetView());
    }
    [[nodiscard]] std::string Join(std::string_view name) const
    {
        std::string path(Path.GetView());
        path += '/';
        path += name;
        return path;
    }
};

std::string GetImageName(uint64 ordinal)
{
    std::string digits = std::to_string(ordinal);
    while (digits.size() < 6)
    {
        digits.insert(digits.begin(), '0');
    }
    return "frame-" + digits + ".png";
}

std::string ReadText(const std::string& path)
{
    foundation::String bytes;
    REQUIRE(test_support::ReadFile(path, bytes) == true);
    return std::string(bytes.GetView());
}

/// Read pixels back out of the stored-block PNG layout the runner writes.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): width then height, as in every image API here.
foundation::Array<uint8> DecodeImage(const std::string& path, uint32 width, uint32 height)
{
    const std::string bytes = ReadText(path);
    const uint8* data = reinterpret_cast<const uint8*>(bytes.data());
    usize offset = PNG_SIGNATURE_BYTES;
    std::string stream;
    while (offset + CHUNK_OVERHEAD_BYTES <= bytes.size())
    {
        uint32 length = 0;
        REQUIRE(foundation::TryReadBigEndian({data + offset, sizeof(uint32)}, length) == true);
        const std::string_view type(bytes.data() + offset + sizeof(uint32), sizeof(uint32));
        if (type == "IDAT")
        {
            stream.append(bytes.data() + offset + CHUNK_HEADER_BYTES, length);
        }
        offset += CHUNK_OVERHEAD_BYTES + length;
    }
    REQUIRE(offset == bytes.size());
    foundation::Array<uint8> raw;
    usize position = ZLIB_HEADER_BYTES;
    bool isFinal = false;
    while (isFinal == false)
    {
        isFinal = (static_cast<uint8>(stream[position]) & 1U) != 0;
        const usize count = static_cast<uint8>(stream[position + 1]) |
                            (static_cast<usize>(static_cast<uint8>(stream[position + 2])) << 8U);
        for (usize index = 0; index < count; ++index)
        {
            REQUIRE(raw.TryAdd(static_cast<uint8>(stream[position + STORED_HEADER_BYTES + index])) == true);
        }
        position += STORED_HEADER_BYTES + count;
    }
    const usize row = static_cast<usize>(width) * SEQUENCE_CAPTURE_PIXEL_BYTES + 1;
    REQUIRE(raw.GetSize() == row * height);
    foundation::Array<uint8> pixels;
    for (usize y = 0; y < height; ++y)
    {
        REQUIRE(raw[y * row] == 0);
        for (usize x = 1; x < row; ++x)
        {
            REQUIRE(pixels.TryAdd(raw[y * row + x]) == true);
        }
    }
    return pixels;
}

struct Manifest final
{
    parsing::JsonDocument Document;
    parsing::JsonValue Root;

    explicit Manifest(const std::string& text)
    {
        parsing::ParseError error;
        parsing::JsonLimits limits;
        limits.MaxObjectMembers = parsing::MAX_JSON_OBJECT_MEMBERS;
        REQUIRE(Document.Read(text, error, limits) == parsing::ParseStatus::Ok);
        Root = Document.Root();
    }
    [[nodiscard]] std::string_view GetText(const char* key) const
    {
        std::string_view value;
        REQUIRE(Root.Get(key).String(value) == true);
        return value;
    }
    [[nodiscard]] parsing::JsonValue GetFrames() const
    {
        return Root.Get("frames");
    }
};

/// Service until the run leaves Pending, checking after every call that no image appears
/// before its record and every committed record's image exists.
SequenceCaptureStatus RunToEnd(SequenceCaptureRunner& inoutRunner,
                               FakeRenderer& inoutRenderer,
                               const ScratchDirectory& directory,
                               uint64 firstOrdinal = 0)
{
    SequenceCaptureStatus status = SequenceCaptureStatus::Pending;
    for (usize call = 0; call < MAX_SERVICE_CALLS && status == SequenceCaptureStatus::Pending; ++call)
    {
        status = inoutRunner.Service(inoutRenderer);
        const uint64 next = inoutRunner.GetNextOrdinal();
        CHECK(test_support::IsExistingPath(directory.Join(GetImageName(next))) == false);
        if (next > firstOrdinal)
        {
            CHECK(test_support::IsExistingPath(directory.Join(GetImageName(next - 1))) == true);
        }
    }
    return status;
}

void CheckCommittedImages(const ScratchDirectory& directory, uint64 end)
{
    const Manifest manifest(ReadText(directory.Join("run.json")));
    const parsing::JsonValue frames = manifest.GetFrames();
    REQUIRE(frames.Count() == end);
    for (uint64 ordinal = 0; ordinal < end; ++ordinal)
    {
        uint64 recorded = 0;
        REQUIRE(frames.At(ordinal).Get("ordinal").Integer(recorded) == true);
        CHECK(recorded == ordinal);
        std::string_view file;
        REQUIRE(frames.At(ordinal).Get("file").String(file) == true);
        CHECK(file == GetImageName(ordinal));
        const foundation::Array<uint8> pixels = DecodeImage(directory.Join(file), WIDTH, HEIGHT);
        CHECK(pixels[0] == static_cast<uint8>(ordinal));
        CHECK(pixels[1] == (ordinal < FRAME_COUNT / 2 ? 1 : 2));
        CHECK(pixels[SEQUENCE_CAPTURE_PIXEL_BYTES * (WIDTH - 1) + 2] == WIDTH - 1);
    }
}

constexpr SequenceCaptureRunDescription DESCRIPTION
{
    .Sequence = "3c9e1f7a-5b2d-4e8f-a1c3-7d6b5e4f3a29",
    .SequenceDigest = "00",
    .World = "0b7e8c1d-2f43-4a96-9d51-6c2e4f8a1b3d",
    .Backend = "fake",
    .Adapter = "fake renderer",
    .RendererProfile = "test",
};
} // namespace

TEST_CASE("Delayed frames still commit all 96 ordinals in order", "[sequence_capture]")
{
    CorridorFixture fixture;
    SequenceCapturePlan plan;
    REQUIRE(fixture.Prepare({ .Width = WIDTH, .Height = HEIGHT }, plan) == SequenceCaptureStatus::Success);
    ScratchDirectory directory;
    FakeRenderer renderer;
    renderer.DelayPolls = 7;
    SequenceCaptureRunner runner;
    CHECK(runner.Service(renderer) == SequenceCaptureStatus::InvalidState);
    REQUIRE(runner.Start(plan, DESCRIPTION, directory.Path.GetView()) == SequenceCaptureStatus::Success);
    REQUIRE(Manifest(ReadText(directory.Join("run.json"))).GetText("state") == "running");

    REQUIRE(RunToEnd(runner, renderer, directory) == SequenceCaptureStatus::Success);
    CHECK(runner.GetState() == SequenceCaptureRunState::Complete);
    CHECK(runner.GetCommittedFrameCount() == FRAME_COUNT);
    CHECK(renderer.WasBegunWhileBusy == false);
    REQUIRE(renderer.Begun.GetSize() == FRAME_COUNT);
    for (uint64 ordinal = 0; ordinal < FRAME_COUNT; ++ordinal)
    {
        CHECK(renderer.Begun[ordinal] == ordinal);
    }
    const Manifest manifest(ReadText(directory.Join("run.json")));
    CHECK(manifest.GetText("state") == "complete");
    CHECK(manifest.Root.Get("failure").Null() == true);
    CheckCommittedImages(directory, FRAME_COUNT);
    // A finished run reports its outcome again without more work.
    CHECK(runner.Service(renderer) == SequenceCaptureStatus::Success);
}

TEST_CASE("A physical camera's optics are recorded per frame for the output extent", "[sequence_capture][physical]")
{
    namespace camera = ludus::gameplay::camera;
    namespace content = ludus::content::sequence_content;
    CorridorFixture fixture;
    content::SequenceBindingRecord& binding = fixture.Document.Bindings[0];
    binding.HasPhysicalSettings = true;
    binding.Physical.Sensor.GateFit = camera::CameraGateFit::Horizontal;
    binding.Physical.Lens.Authority = camera::CameraFieldOfViewAuthority::FocalLength;
    binding.Physical.Lens.VerticalFov = 0;
    binding.Physical.Lens.FocalLengthMillimetres = 36;
    binding.Physical.Lens.FNumber = 2;
    binding.Physical.Lens.IsFocusedAtInfinity = true;
    binding.Physical.Lens.FocusDistance = 0;
    binding.Physical.Effects.DepthOfField = camera::CameraEffectPolicy::Physical;
    // Complete lens tracks do not combine with physical settings.
    usize kept = 0;
    for (usize index = 0; index < fixture.Document.Tracks.GetSize(); ++index)
    {
        const content::SequenceTrackRecord track = fixture.Document.Tracks[index];
        if (track.BindingId != binding.BindingId ||
            track.Channel != ludus::gameplay::sequencer::SequenceChannel::CameraLens)
        {
            fixture.Document.Tracks[kept] = track;
            ++kept;
        }
    }
    fixture.Document.Tracks.Resize(kept);
    REQUIRE(content::TryMakeSequenceDefinition(fixture.Document, fixture.Definition) ==
            content::SequenceContentStatus::Success);

    SequenceCapturePlan plan;
    REQUIRE(fixture.Prepare({ .Width = WIDTH, .Height = HEIGHT }, plan) == SequenceCaptureStatus::Success);
    ScratchDirectory directory;
    FakeRenderer renderer;
    SequenceCaptureRunner runner;
    REQUIRE(runner.Start(plan, DESCRIPTION, directory.Path.GetView()) == SequenceCaptureStatus::Success);
    REQUIRE(RunToEnd(runner, renderer, directory) == SequenceCaptureStatus::Success);
    const Manifest manifest(ReadText(directory.Join("run.json")));
    const parsing::JsonValue physical = manifest.GetFrames().At(0).Get("camera");
    double number = 0;
    // A 36 mm wide gate behind a 36 mm lens in a 16:9 output is 20.25 mm high.
    REQUIRE(physical.Get("lens").Get("vertical_fov_radians").Number(number) == true);
    CHECK(std::abs(number - 2 * std::atan(20.25 / 72)) < 1e-6);
    const parsing::JsonValue optics = physical.Get("optics");
    REQUIRE(optics.Get("focal_length_mm").Number(number) == true);
    CHECK(number == 36);
    REQUIRE(optics.Get("aperture_diameter").Number(number) == true);
    CHECK(std::abs(number - 0.018) < 1e-8);
    std::string_view focus;
    REQUIRE(optics.Get("focus_distance").String(focus) == true);
    CHECK(focus == "infinity");
    REQUIRE(optics.Get("gate_mm").At(1).Number(number) == true);
    CHECK(std::abs(number - 20.25) < 1e-5);
    // The other camera has no physical settings, so its record is unchanged.
    CHECK(manifest.GetFrames().At(FRAME_COUNT - 1).Get("camera").Get("optics").Valid() == false);
}

TEST_CASE("The manifest records the object poses each image was drawn with", "[sequence_capture]")
{
    CorridorFixture fixture(OBJECT_FIXTURE);
    SequenceCapturePlan complete;
    SequenceCapturePlan subset;
    REQUIRE(fixture.Prepare({ .Width = WIDTH, .Height = HEIGHT }, complete) == SequenceCaptureStatus::Success);
    REQUIRE(fixture.Prepare({ .FirstOrdinal = FRAME_COUNT - 1, .FrameCount = 1, .Width = WIDTH, .Height = HEIGHT },
                            subset) == SequenceCaptureStatus::Success);
    const auto run = [](const SequenceCapturePlan& plan, const ScratchDirectory& directory, uint64 firstOrdinal) {
        FakeRenderer renderer;
        SequenceCaptureRunner runner;
        REQUIRE(runner.Start(plan, DESCRIPTION, directory.Path.GetView()) == SequenceCaptureStatus::Success);
        REQUIRE(RunToEnd(runner, renderer, directory, firstOrdinal) == SequenceCaptureStatus::Success);
        CHECK(renderer.OverrideCount == plan.GetScene().GetOverrideCount());
    };
    const auto readDigest = [](const ScratchDirectory& directory, uint64 index) {
        const Manifest manifest(ReadText(directory.Join("run.json")));
        const parsing::JsonValue objects = manifest.GetFrames().At(index).Get("objects");
        uint64 count = 0;
        REQUIRE(objects.Get("count").Integer(count) == true);
        CHECK(count == 3);
        std::string_view digest;
        REQUIRE(objects.Get("sha256").String(digest) == true);
        return std::string(digest);
    };
    ScratchDirectory full;
    ScratchDirectory last;
    run(complete, full, 0);
    run(subset, last, FRAME_COUNT - 1);
    // Every frame moves an object, so neighbouring digests differ; an ordinal captured alone matches.
    CHECK(readDigest(full, 0) != readDigest(full, 1));
    CHECK(readDigest(full, FRAME_COUNT - 1) == readDigest(last, 0));
}

TEST_CASE("Injected delay changes neither images nor the manifest", "[sequence_capture]")
{
    CorridorFixture fixture;
    SequenceCapturePlan plan;
    REQUIRE(fixture.Prepare({ .Width = WIDTH, .Height = HEIGHT }, plan) == SequenceCaptureStatus::Success);
    ScratchDirectory prompt;
    ScratchDirectory delayed;
    for (const ScratchDirectory* directory : {&prompt, &delayed})
    {
        FakeRenderer renderer;
        renderer.DelayPolls = directory == &prompt ? 0 : 13;
        SequenceCaptureRunner runner;
        REQUIRE(runner.Start(plan, DESCRIPTION, directory->Path.GetView()) == SequenceCaptureStatus::Success);
        REQUIRE(RunToEnd(runner, renderer, *directory) == SequenceCaptureStatus::Success);
    }
    CHECK(ReadText(prompt.Join("run.json")) == ReadText(delayed.Join("run.json")));
    for (uint64 ordinal = 0; ordinal < FRAME_COUNT; ++ordinal)
    {
        CHECK(ReadText(prompt.Join(GetImageName(ordinal))) == ReadText(delayed.Join(GetImageName(ordinal))));
    }
}

TEST_CASE("A failed frame stops the run and keeps earlier commits", "[sequence_capture]")
{
    constexpr uint64 FAILING_ORDINAL = 5;
    CorridorFixture fixture;
    SequenceCapturePlan plan;
    REQUIRE(fixture.Prepare({ .Width = WIDTH, .Height = HEIGHT }, plan) == SequenceCaptureStatus::Success);
    ScratchDirectory directory;
    FakeRenderer renderer;
    renderer.DelayPolls = 2;
    renderer.FailingOrdinal = FAILING_ORDINAL;
    SequenceCaptureRunner runner;
    REQUIRE(runner.Start(plan, DESCRIPTION, directory.Path.GetView()) == SequenceCaptureStatus::Success);
    REQUIRE(RunToEnd(runner, renderer, directory) == SequenceCaptureStatus::ReadbackFailed);
    CHECK(runner.GetState() == SequenceCaptureRunState::Failed);
    CHECK(runner.GetCommittedFrameCount() == FAILING_ORDINAL);
    CHECK(runner.GetFailure().HasOrdinal == true);
    CHECK(runner.GetFailure().Ordinal == FAILING_ORDINAL);
    CHECK(renderer.AbandonCount == 1);
    CHECK(runner.Service(renderer) == SequenceCaptureStatus::ReadbackFailed);

    const Manifest manifest(ReadText(directory.Join("run.json")));
    CHECK(manifest.GetText("state") == "failed");
    std::string_view cause;
    REQUIRE(manifest.Root.Get("failure").Get("status").String(cause) == true);
    CHECK(cause == "readback-failed");
    uint64 ordinal = 0;
    REQUIRE(manifest.Root.Get("failure").Get("ordinal").Integer(ordinal) == true);
    CHECK(ordinal == FAILING_ORDINAL);
    CheckCommittedImages(directory, FAILING_ORDINAL);
    CHECK(test_support::IsExistingPath(directory.Join(GetImageName(FAILING_ORDINAL))) == false);
}

TEST_CASE("Cancel keeps committed images and records the cancellation", "[sequence_capture]")
{
    constexpr usize COMMITTED = 3;
    CorridorFixture fixture;
    SequenceCapturePlan plan;
    REQUIRE(fixture.Prepare({ .Width = WIDTH, .Height = HEIGHT }, plan) == SequenceCaptureStatus::Success);
    ScratchDirectory directory;
    FakeRenderer renderer;
    SequenceCaptureRunner runner;
    REQUIRE(runner.Start(plan, DESCRIPTION, directory.Path.GetView()) == SequenceCaptureStatus::Success);
    while (runner.GetCommittedFrameCount() < COMMITTED)
    {
        REQUIRE(runner.Service(renderer) == SequenceCaptureStatus::Pending);
    }
    // Begin the next frame, then cancel it in flight.
    REQUIRE(runner.Service(renderer) == SequenceCaptureStatus::Pending);
    CHECK(runner.Cancel(renderer) == SequenceCaptureStatus::Cancelled);
    CHECK(renderer.AbandonCount == 1);
    CHECK(runner.Cancel(renderer) == SequenceCaptureStatus::InvalidState);
    CHECK(runner.Service(renderer) == SequenceCaptureStatus::Cancelled);
    const Manifest manifest(ReadText(directory.Join("run.json")));
    CHECK(manifest.GetText("state") == "cancelled");
    CheckCommittedImages(directory, COMMITTED);
}

TEST_CASE("A run never overwrites an existing manifest or image", "[sequence_capture]")
{
    constexpr uint64 BLOCKED_ORDINAL = 2;
    CorridorFixture fixture;
    SequenceCapturePlan plan;
    REQUIRE(fixture.Prepare({ .Width = WIDTH, .Height = HEIGHT }, plan) == SequenceCaptureStatus::Success);

    ScratchDirectory used;
    {
        FakeRenderer renderer;
        SequenceCaptureRunner runner;
        REQUIRE(runner.Start(plan, DESCRIPTION, used.Path.GetView()) == SequenceCaptureStatus::Success);
        REQUIRE(RunToEnd(runner, renderer, used) == SequenceCaptureStatus::Success);
    }
    const std::string manifest = ReadText(used.Join("run.json"));
    SequenceCaptureRunner second;
    CHECK(second.Start(plan, DESCRIPTION, used.Path.GetView()) == SequenceCaptureStatus::OutputExists);
    CHECK(second.GetState() == SequenceCaptureRunState::Idle);
    CHECK(ReadText(used.Join("run.json")) == manifest);

    ScratchDirectory blocked;
    constexpr std::string_view FOREIGN = "not an image";
    REQUIRE(test_support::WriteFile(blocked.Join(GetImageName(BLOCKED_ORDINAL)),
                                    {reinterpret_cast<const uint8*>(FOREIGN.data()), FOREIGN.size()}) == true);
    FakeRenderer renderer;
    SequenceCaptureRunner runner;
    REQUIRE(runner.Start(plan, DESCRIPTION, blocked.Path.GetView()) == SequenceCaptureStatus::Success);
    SequenceCaptureStatus status = SequenceCaptureStatus::Pending;
    for (usize call = 0; call < MAX_SERVICE_CALLS && status == SequenceCaptureStatus::Pending; ++call)
    {
        status = runner.Service(renderer);
    }
    CHECK(status == SequenceCaptureStatus::OutputExists);
    CHECK(runner.GetFailure().Ordinal == BLOCKED_ORDINAL);
    CHECK(runner.GetCommittedFrameCount() == BLOCKED_ORDINAL);
    CHECK(ReadText(blocked.Join(GetImageName(BLOCKED_ORDINAL))) == FOREIGN);
}

TEST_CASE("Start validates its plan and provenance before writing", "[sequence_capture]")
{
    ScratchDirectory directory;
    SequenceCapturePlan unprepared;
    SequenceCaptureRunner runner;
    CHECK(runner.Start(unprepared, DESCRIPTION, directory.Path.GetView()) == SequenceCaptureStatus::InvalidArgument);

    CorridorFixture fixture;
    SequenceCapturePlan plan;
    REQUIRE(fixture.Prepare({ .Width = WIDTH, .Height = HEIGHT }, plan) == SequenceCaptureStatus::Success);
    SequenceCaptureRunDescription description = DESCRIPTION;
    description.Adapter = "line\nbreak";
    CHECK(runner.Start(plan, description, directory.Path.GetView()) == SequenceCaptureStatus::InvalidArgument);
    CHECK(runner.Start(plan, DESCRIPTION, "") == SequenceCaptureStatus::InvalidArgument);
    CHECK(test_support::IsExistingPath(directory.Join("run.json")) == false);
    CHECK(runner.GetState() == SequenceCaptureRunState::Idle);
}

TEST_CASE("The PNG encoder writes checksummed chunks around stored rows", "[sequence_capture]")
{
    constexpr uint32 IEND_CRC = 0xAE426082U;
    constexpr std::string_view IEND = "IEND";
    CHECK(ludus::content::png::UpdateCrc32(0, {reinterpret_cast<const uint8*>(IEND.data()), IEND.size()}) == IEND_CRC);

    constexpr uint32 IMAGE_WIDTH = 2;
    constexpr uint32 IMAGE_HEIGHT = 2;
    constexpr usize ROW_PITCH = 12; // Two RGBA pixels and four bytes of row padding.
    const foundation::StaticArray<uint8, ROW_PITCH * IMAGE_HEIGHT> pixels{
        1, 2, 3, 4, 5, 6, 7, 8, 0xEE, 0xEE, 0xEE, 0xEE, 9, 10, 11, 12, 13, 14, 15, 16, 0xEE, 0xEE, 0xEE, 0xEE,
    };
    usize bytes = 0;
    REQUIRE(ludus::content::png::TryGetPngBytes(IMAGE_WIDTH, IMAGE_HEIGHT, bytes) == true);
    foundation::Array<uint8> encoded;
    REQUIRE(encoded.TryResize(bytes) == true);
    CHECK(ludus::content::png::TryEncodePng({pixels.GetData(), pixels.GetSize()},
                                            ROW_PITCH,
                                            IMAGE_WIDTH,
                                            IMAGE_HEIGHT,
                                            {encoded.GetData(), encoded.GetSize() - 1}) == false);
    CHECK(ludus::content::png::TryEncodePng({pixels.GetData(), pixels.GetSize() - 5},
                                            ROW_PITCH,
                                            IMAGE_WIDTH,
                                            IMAGE_HEIGHT,
                                            {encoded.GetData(), encoded.GetSize()}) == false);
    REQUIRE(ludus::content::png::TryEncodePng({pixels.GetData(), pixels.GetSize()},
                                              ROW_PITCH,
                                              IMAGE_WIDTH,
                                              IMAGE_HEIGHT,
                                              {encoded.GetData(), encoded.GetSize()}) == true);
    ScratchDirectory directory;
    const std::string path = directory.Join("image.png");
    REQUIRE(test_support::WriteFile(path, {encoded.GetData(), encoded.GetSize()}) == true);
    const foundation::Array<uint8> decoded = DecodeImage(path, IMAGE_WIDTH, IMAGE_HEIGHT);
    const foundation::StaticArray<uint8, static_cast<usize>(IMAGE_WIDTH) * IMAGE_HEIGHT * SEQUENCE_CAPTURE_PIXEL_BYTES>
        expected{
            1,
            2,
            3,
            4,
            5,
            6,
            7,
            8,
            9,
            10,
            11,
            12,
            13,
            14,
            15,
            16,
    };
    REQUIRE(decoded.GetSize() == expected.GetSize());
    for (usize index = 0; index < expected.GetSize(); ++index)
    {
        CHECK(decoded[index] == expected[index]);
    }
}

TEST_CASE("Proof and full graph runs resolve the same absolute samples across a moved cut", "[sequence_capture]")
{
    CorridorFixture fixture;
    for (const uint64 cut : {48U, 49U})
    {
        fixture.Document.CameraSelection[0].EndTick = cut * 2000;
        fixture.Document.CameraSelection[1].StartTick = cut * 2000;
        fixture.Rebuild();
        SequenceCapturePlan plan;
        REQUIRE(fixture.Prepare({ .Width = WIDTH, .Height = HEIGHT }, plan) == SequenceCaptureStatus::Success);
        foundation::Array<uint64> ordinals;
        REQUIRE(TrySelectSequenceProof(plan, ordinals) == SequenceCaptureStatus::Success);
        constexpr usize PROOF_COUNT = 6;
        const foundation::StaticArray<uint64, PROOF_COUNT> expectedOrdinals{{0, cut - 2, cut - 1, cut, cut + 1, 95}};
        REQUIRE(ordinals.GetSize() == expectedOrdinals.GetSize());
        for (usize i = 0; i < expectedOrdinals.GetSize(); ++i)
        {
            REQUIRE(ordinals[i] == expectedOrdinals[i]);
        }
        FakeRenderer full;
        FakeRenderer proof;
        proof.DelayPolls = 5;
        for (FakeRenderer* renderer : {&full, &proof})
        {
            ScratchDirectory directory;
            SequenceCaptureRunner runner;
            SequenceCaptureRunDescription description = DESCRIPTION;
            description.RendererProfile = "independent-graph";
            description.Seed = 712;
            description.Samples = renderer == &full ? 32 : 2;
            if (renderer == &proof)
            {
                description.Proof = {ordinals.GetData(), ordinals.GetSize()};
            }
            REQUIRE(runner.Start(plan, description, directory.Path.GetView()) == SequenceCaptureStatus::Success);
            SequenceCaptureStatus status = SequenceCaptureStatus::Pending;
            for (usize step = 0; status == SequenceCaptureStatus::Pending && step < MAX_SERVICE_CALLS; ++step)
            {
                status = runner.Service(*renderer);
            }
            REQUIRE(status == SequenceCaptureStatus::Success);
            const Manifest manifest(ReadText(directory.Join("run.json")));
            CHECK(manifest.GetText("state") == "complete");
            CHECK(test_support::IsExistingPath(directory.Join("frame-000048.lurgcap")) == true);
            CHECK(test_support::IsExistingPath(directory.Join("frame-000001.png")) == (renderer == &full));
        }
        REQUIRE(full.Samples.GetSize() == FRAME_COUNT);
        REQUIRE(proof.Samples.GetSize() == ordinals.GetSize());
        for (usize index = 0; index < ordinals.GetSize(); ++index)
        {
            const SequenceCaptureFrame& expected = full.Samples[ordinals[index]];
            const SequenceCaptureFrame& actual = proof.Samples[index];
            CHECK(actual.CameraBindingId == (ordinals[index] < cut ? 1 : 2));
            CHECK(actual.Camera == expected.Camera);
            CHECK(actual.Time.Tick == expected.Time.Tick);
            CHECK(actual.Time.Numerator == expected.Time.Numerator);
            CHECK(actual.Time.Denominator == expected.Time.Denominator);
            CHECK(actual.SamplingRevision == expected.SamplingRevision);
            CHECK(actual.SamplingRevision == 712 + ordinals[index]);
        }
    }
}

TEST_CASE("A stale or partially converged graph frame cannot commit", "[sequence_capture]")
{
    CorridorFixture fixture(OBJECT_FIXTURE);
    SequenceCapturePlan plan;
    REQUIRE(fixture.Prepare({ .Width = WIDTH, .Height = HEIGHT }, plan) == SequenceCaptureStatus::Success);
    ScratchDirectory directory;
    SequenceCaptureRunner runner;
    FakeRenderer renderer;
    SECTION("short final pixel")
    {
        renderer.ShortOrdinal = 1;
    }
    SECTION("previous lighting generation")
    {
        renderer.StaleOrdinal = 1;
    }
    SequenceCaptureRunDescription description = DESCRIPTION;
    description.Samples = 4;
    const foundation::StaticArray<uint64, 2> duplicate{{1, 1}};
    description.Proof = duplicate;
    CHECK(runner.Start(plan, description, directory.Path.GetView()) == SequenceCaptureStatus::OutOfRange);
    description.Proof = {};
    REQUIRE(runner.Start(plan, description, directory.Path.GetView()) == SequenceCaptureStatus::Success);
    CHECK(RunToEnd(runner, renderer, directory) == SequenceCaptureStatus::ReadbackFailed);
    CHECK(runner.GetCommittedFrameCount() == 1);
    CHECK(runner.GetFailure().Ordinal == 1);
    CHECK(test_support::IsExistingPath(directory.Join("frame-000001.lurgcap")) == false);
}

TEST_CASE("Cancelling a delayed proof preserves only complete graph pairs", "[sequence_capture]")
{
    CorridorFixture fixture;
    SequenceCapturePlan plan;
    REQUIRE(fixture.Prepare({ .Width = WIDTH, .Height = HEIGHT }, plan) == SequenceCaptureStatus::Success);
    ScratchDirectory directory;
    FakeRenderer renderer;
    renderer.DelayPolls = 4;
    SequenceCaptureRunner runner;
    SequenceCaptureRunDescription description = DESCRIPTION;
    description.Samples = 2;
    const foundation::StaticArray<uint64, 2> ordinals{{47, 48}};
    description.Proof = ordinals;
    REQUIRE(runner.Start(plan, description, directory.Path.GetView()) == SequenceCaptureStatus::Success);
    for (usize call = 0; call < MAX_SERVICE_CALLS && runner.GetCommittedFrameCount() == 0; ++call)
    {
        REQUIRE(runner.Service(renderer) == SequenceCaptureStatus::Pending);
    }
    REQUIRE(runner.GetCommittedFrameCount() == 1);
    REQUIRE(runner.Service(renderer) == SequenceCaptureStatus::Pending);
    CHECK(runner.Cancel(renderer) == SequenceCaptureStatus::Cancelled);
    CHECK(renderer.AbandonCount == 1);
    CHECK(test_support::IsExistingPath(directory.Join("frame-000047.lurgcap")) == true);
    CHECK(test_support::IsExistingPath(directory.Join("frame-000047.png")) == true);
    CHECK(test_support::IsExistingPath(directory.Join("frame-000048.lurgcap")) == false);
    CHECK(test_support::IsExistingPath(directory.Join("frame-000048.png")) == false);
    const Manifest manifest(ReadText(directory.Join("run.json")));
    CHECK(manifest.GetText("state") == "cancelled");
}
