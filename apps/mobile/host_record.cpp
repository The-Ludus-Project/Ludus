#include "host_record.hpp"

#include <ludus/foundation/base/config.h>
#include <ludus/foundation/base/target.hpp>
#include <ludus/foundation/base/version.hpp>

#include <unistd.h>
#if defined(LUDUS_PLATFORM_ANDROID)
#    include <android/log.h>
#endif

namespace ludus::mobile
{
#if defined(LUDUS_PLATFORM_ANDROID)
void ReportEvent(const Event& event) noexcept
{
    const char* target = foundation::TargetOsName(foundation::kTarget.Os);
    const char* build = foundation::git_revision().data();
    __android_log_print(ANDROID_LOG_INFO,
                        "LudusM1",
                        "event=%s pid=%d ms=%llu seq=%llu generation=%llu ticks=%llu target=%s build=%s",
                        event.Name,
                        getpid(),
                        static_cast<unsigned long long>(ReadWallMilliseconds()),
                        static_cast<unsigned long long>(event.AtEvent.Sequence),
                        static_cast<unsigned long long>(event.AtEvent.Generation),
                        static_cast<unsigned long long>(event.AtEvent.Ticks),
                        target,
                        build);
}
void WriteGraphicsRecord(const graphics::rhi::mobile::GraphicsEvent& event, uint64 host) noexcept
{
    __android_log_print(ANDROID_LOG_INFO,
                        "LudusM2",
                        "event=%s pid=%d ms=%llu host=%llu window=%llu swapchain=%llu first=%llu second=%llu "
                        "third=%llu fourth=%llu status=%d build=%s detail=%s",
                        event.Name,
                        getpid(),
                        static_cast<unsigned long long>(ReadWallMilliseconds()),
                        static_cast<unsigned long long>(host),
                        static_cast<unsigned long long>(event.Window),
                        static_cast<unsigned long long>(event.Swapchain),
                        static_cast<unsigned long long>(event.First),
                        static_cast<unsigned long long>(event.Second),
                        static_cast<unsigned long long>(event.Third),
                        static_cast<unsigned long long>(event.Fourth),
                        event.Status,
                        foundation::git_revision().data(),
                        event.Detail);
}
#endif
} // namespace ludus::mobile
