#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include "internal/impl.hpp"

#include <new>

namespace ludus::audio
{
namespace
{
constexpr usize WORKLET_STACK_BYTES = 128 * 1024;
constexpr usize DECODER_STACK_BYTES = 256 * 1024;
constexpr usize WASM_STACK_ALIGNMENT = 16;
constexpr uint32 HOLD_COMMAND_CONSUMER = 1;
constexpr uint32 PAUSE_BEFORE_COMMAND_PUBLICATION = 2;
constexpr usize MAX_RENDER_FRAMES = CONTROL_QUANTUM_FRAMES * 4;
constexpr usize STEREO_CHANNELS = 2;
static_assert(std::atomic<uint32>::is_always_lock_free && std::atomic<uint64>::is_always_lock_free);

enum class BrowserState : uint32
{
    Pending,
    Ready,
    Suspended,
    Failed,
    Closing,
    Closed,
    CloseFailed,
};

using BrowserRender = float32* (*)(void*, uint32) noexcept;
using BrowserDecode = void (*)(void*) noexcept;

// The JS host accepts only numeric generation keys on the owner. The two
// shared pointers are borrowed exclusively inside their respective guest gates.
extern "C" {
bool IsBrowserAudioSupported() noexcept;
int32 OpenBrowserAudioContext(uint32 generation, uint32 rate) noexcept;
void StartBrowserAudioGuests(uint32 generation,
                             BrowserRender render,
                             void* renderer,
                             void* workletStack,
                             usize workletBytes,
                             void* workerStack,
                             usize workerBytes,
                             uint32 maxFrames,
                             usize workletThreadLocalBytes,
                             std::atomic<uint32>* commandProbe,
                             BrowserDecode refill) noexcept;
void ObserveBrowserCommandPublication(uint32 generation) noexcept;
bool ResumeBrowserAudioContext(uint32 generation) noexcept;
BrowserState GetBrowserAudioState(uint32 generation) noexcept;
bool PostBrowserAudioDecode(uint32 generation, BrowserDecode decode, void* job) noexcept;
void CloseBrowserAudioContext(uint32 generation) noexcept;
void ReleaseBrowserAudioSession(uint32 generation) noexcept;
}

} // namespace

struct AudioSystem::Impl::BrowserPreparation final
{
    foundation::Array<uint8> Encoded;
    ClipDescriptor Clip;
    StreamDescriptor Stream;
    uint32 SampleRate = 0;
    bool IsStream = false;
    PreparedClip Prepared;
    foundation::core::UniquePtr<internal::StreamData> PreparedStream;
    std::atomic<bool> IsPublished{false};
    std::atomic<Status> Result{Status::Pending};
};

struct AudioSystem::Impl::BrowserDevice final
{
    alignas(WASM_STACK_ALIGNMENT) foundation::StaticArray<uint8, WORKLET_STACK_BYTES> WorkletStack;
    alignas(WASM_STACK_ALIGNMENT) foundation::StaticArray<uint8, DECODER_STACK_BYTES> DecoderStack;
    foundation::StaticArray<float32, MAX_RENDER_FRAMES * STEREO_CHANNELS> Output;
    foundation::core::UniquePtr<BrowserPreparation> Job;
    Impl* ControlOrNull = nullptr;
    uint32 StartingRefillIndex = 0;
    Impl* RendererOrNull = nullptr;
    bool HasContext = false;
    std::atomic<bool> IsRendererPublished{false};
    std::atomic<uint32> CommandProbe{0};

    static float32* Render(void* renderer, uint32 frames) noexcept
    {
        BrowserDevice& device = *static_cast<BrowserDevice*>(renderer);
        float32* output = device.Output.GetData();
        if (device.IsRendererPublished.load(std::memory_order_acquire) == true)
        {
            device.RendererOrNull->RenderPreparedFrames(output, BufferLayout::Planar, frames);
        }
        return output;
    }

    static void Decode(void* jobStorage) noexcept
    {
        BrowserPreparation& job = *static_cast<BrowserPreparation*>(jobStorage);
        if (job.IsPublished.load(std::memory_order_acquire) == false)
        {
            return;
        }
        const std::span<const uint8> bytes{job.Encoded.GetData(), job.Encoded.GetSize()};
        Status result;
        if (job.IsStream == true)
        {
            job.PreparedStream.Reset(new (std::nothrow) internal::StreamData{});
            result = job.PreparedStream.Get() != nullptr ? job.PreparedStream->Open(bytes, job.Stream, job.SampleRate)
                                                         : Status::OutOfMemory;
        }
        else
        {
            result = job.Prepared.Decode(bytes, job.Clip, job.SampleRate);
        }
        job.Result.store(result, std::memory_order_release);
    }

    static void Refill(void* deviceStorage) noexcept
    {
        BrowserDevice& device = *static_cast<BrowserDevice*>(deviceStorage);
        if (device.IsRendererPublished.load(std::memory_order_acquire) == true)
        {
            device.ControlOrNull->RefillStreams(device.StartingRefillIndex);
        }
    }
};

Status AudioSystem::Impl::StartBrowserDevice() noexcept
{
    if (IsBrowserAudioSupported() == false)
    {
        return Status::Unsupported;
    }
    BrowserOrNull = new (std::nothrow) BrowserDevice{};
    if (BrowserOrNull == nullptr)
    {
        return Status::OutOfMemory;
    }
    State = SystemState::Starting;
    return Status::Pending;
}

Status AudioSystem::Impl::ResumeBrowserDevice() noexcept
{
    BrowserDevice& browser = *BrowserOrNull;
    if (Shutdown != ShutdownState::NotStarted || State == SystemState::Failed)
    {
        return Status::NotReady;
    }
    if (browser.HasContext == true)
    {
        return ResumeBrowserAudioContext(Session) == true ? Status::Pending : Status::NotReady;
    }
    const int32 actualRate = OpenBrowserAudioContext(Session, SampleRate);
    if (actualRate == 0)
    {
        return Status::NotReady;
    }
    if (actualRate < 0)
    {
        BrowserStatus = Status::DeviceError;
        State = SystemState::Failed;
        return BrowserStatus;
    }
    browser.HasContext = true;
    SampleRate = static_cast<uint32>(actualRate);
    Impl* rendererOrNull = new (std::nothrow) Impl();
    if (rendererOrNull == nullptr || InitializeDeviceRenderer(*rendererOrNull) == false)
    {
        delete rendererOrNull;
        BrowserStatus = Status::OutOfMemory;
        State = SystemState::Failed;
        return BrowserStatus;
    }
    Renderer = rendererOrNull;
    browser.RendererOrNull = rendererOrNull;
    browser.ControlOrNull = this;
    browser.IsRendererPublished.store(true, std::memory_order_release);
    StartBrowserAudioGuests(Session,
                            BrowserDevice::Render,
                            &browser,
                            browser.WorkletStack.GetData(),
                            WORKLET_STACK_BYTES,
                            browser.DecoderStack.GetData(),
                            DECODER_STACK_BYTES,
                            static_cast<uint32>(MAX_RENDER_FRAMES),
                            __builtin_wasm_tls_size(),
                            &browser.CommandProbe,
                            BrowserDevice::Refill);
    return Status::Pending;
}

void AudioSystem::Impl::ServiceBrowserDevice() noexcept
{
    if (BrowserOrNull->HasContext == false || State == SystemState::Failed)
    {
        if (Shutdown == ShutdownState::NotStarted)
        {
            return;
        }
    }
    const BrowserState browserState = GetBrowserAudioState(Session);
    switch (browserState)
    {
        case BrowserState::Pending:
            break;
        case BrowserState::Ready:
            State = SystemState::Ready;
            BrowserStatus = Status::Ok;
            break;
        case BrowserState::Suspended:
            State = SystemState::Suspended;
            BrowserStatus = Status::Suspended;
            break;
        case BrowserState::Failed:
            State = SystemState::Failed;
            BrowserStatus = Status::DeviceError;
            break;
        case BrowserState::Closing:
            break;
        case BrowserState::Closed:
            ReleaseBrowserAudioSession(Session);
            CollectRender();
            delete Renderer;
            Renderer = nullptr;
            delete BrowserOrNull;
            BrowserOrNull = nullptr;
            FinishShutdown();
            break;
        case BrowserState::CloseFailed:
            if (BrowserStatus == Status::Ok || BrowserStatus == Status::Pending || BrowserStatus == Status::Suspended)
            {
                BrowserStatus = Status::DeviceError;
            }
            State = SystemState::Failed;
            Shutdown = ShutdownState::Failed;
            break;
    }
}

void AudioSystem::Impl::CloseBrowserDevice() noexcept
{
    if (Shutdown != ShutdownState::NotStarted)
    {
        return;
    }
    if (State != SystemState::Failed && BrowserOrNull->HasContext == true &&
        GetBrowserAudioState(Session) == BrowserState::Failed)
    {
        BrowserStatus = Status::DeviceError;
    }
    State = SystemState::Stopping;
    Shutdown = ShutdownState::ClosingContext;
    CloseBrowserAudioContext(Session);
}

bool AudioSystem::Impl::IsBrowserConsumerHeld() const noexcept
{
    return BrowserOrNull != nullptr &&
           (BrowserOrNull->CommandProbe.load(std::memory_order_acquire) & HOLD_COMMAND_CONSUMER) != 0;
}

bool AudioSystem::Impl::PublishBrowserCommands(std::span<const QueuedCommand> commands) noexcept
{
    if ((BrowserOrNull->CommandProbe.load(std::memory_order_acquire) & PAUSE_BEFORE_COMMAND_PUBLICATION) != 0)
    {
        return CommandRing.TryPublishBatchAtBarrier(commands,
                                                    [this]() noexcept { ObserveBrowserCommandPublication(Session); });
    }
    return CommandRing.TryPublishBatch(commands);
}

Status AudioSystem::Impl::BeginBrowserPreparation(foundation::BorrowedView<const uint8> encoded,
                                                  const ClipDescriptor* clipOrNull,
                                                  const StreamDescriptor* streamOrNull) noexcept
{
    if (State != SystemState::Ready)
    {
        return State == SystemState::Suspended ? Status::Suspended : Status::NotReady;
    }
    if (BrowserOrNull->Job.Get() != nullptr)
    {
        return Status::QueueFull;
    }
    if (encoded.IsValid() == false || encoded.IsEmpty() == true)
    {
        return Status::InvalidArgument;
    }
    if (streamOrNull != nullptr && FindAvailableStreamSlot() == StreamInstances)
    {
        return Status::StreamCapacity;
    }
    uint64 encodedRoom = BROWSER_ENCODED_CAP_BYTES;
    for (uint32 index = 0; index < StreamInstances; ++index)
    {
        const internal::StreamSlot& stream = Streams[index];
        if (stream.InUse == true)
        {
            encodedRoom -= stream.Data->EncodedBytes;
        }
    }
    if (encoded.GetSize() > encodedRoom)
    {
        return Status::AssetCapacity;
    }
    BrowserPreparation* jobOrNull = new (std::nothrow) BrowserPreparation{};
    foundation::core::UniquePtr<BrowserPreparation> job(jobOrNull);
    if (job.Get() == nullptr || job->Encoded.TryResize(encoded.GetSize()) == false)
    {
        return Status::OutOfMemory;
    }
    const uint8* source = encoded.GetDataOrNull();
    uint8* destination = job->Encoded.GetData();
    for (usize index = 0; index < encoded.GetSize(); ++index)
    {
        destination[index] = source[index];
    }
    job->SampleRate = SampleRate;
    if (streamOrNull != nullptr)
    {
        job->Stream = *streamOrNull;
        job->IsStream = true;
    }
    else
    {
        LUDUS_ASSERT(clipOrNull != nullptr);
        job->Clip = *clipOrNull;
    }
    job->IsPublished.store(true, std::memory_order_release);
    if (PostBrowserAudioDecode(Session, BrowserDevice::Decode, job.Get()) == false)
    {
        return Status::DeviceError;
    }
    BrowserOrNull->Job = foundation::Move(job);
    return Status::Pending;
}

Status AudioSystem::Impl::GetBrowserPreparation(bool isStream) const noexcept
{
    const BrowserPreparation* jobOrNull = BrowserOrNull->Job.Get();
    if (jobOrNull == nullptr || jobOrNull->IsStream != isStream ||
        (State != SystemState::Ready && State != SystemState::Suspended))
    {
        return Status::NotReady;
    }
    return State == SystemState::Suspended ? Status::Pending : jobOrNull->Result.load(std::memory_order_acquire);
}

Status AudioSystem::Impl::PollBrowserClip(AudioSystem& inoutSystem, ClipHandle& outClip) noexcept
{
    Status result = GetBrowserPreparation(false);
    if (result == Status::Pending || result == Status::NotReady)
    {
        return result;
    }
    if (result == Status::Ok)
    {
        result = inoutSystem.InstallClip(BrowserOrNull->Job->Prepared, outClip);
    }
    BrowserOrNull->Job.Reset();
    return result;
}

Status AudioSystem::Impl::PollBrowserStream(StreamHandle& outStream) noexcept
{
    Status result = GetBrowserPreparation(true);
    if (result == Status::Pending || result == Status::NotReady)
    {
        return result;
    }
    if (result == Status::Ok)
    {
        const uint32 index = FindAvailableStreamSlot();
        if (index == StreamInstances)
        {
            result = Status::StreamCapacity;
        }
        else
        {
            internal::StreamData* data = BrowserOrNull->Job->PreparedStream.Release();
            outStream = PublishPreparedStream(index, *data);
        }
    }
    BrowserOrNull->Job.Reset();
    return result;
}
} // namespace ludus::audio
