#include "internal/adapter.h"
#include "internal/owner.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/category.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/foundation/strings/utf8.hpp>

namespace ludus::graphics::rhi
{
namespace
{
using foundation::usize;
constexpr foundation::logging::LogCategory LOG_RHI{"RHI"};

/// Explicit adapter request of one owner slot (R14c); each owner may select its own adapter.
struct AdapterRequest final
{
    bool IsRequested = false;
    AdapterIdentity Identity;
};
foundation::StaticArray<AdapterRequest, MAX_DEVICE_OWNERS> gAdapterRequests{};
/// The adapter request of the bound owner slot.
AdapterRequest& GetAdapterRequest() noexcept
{
    return gAdapterRequests[internal::GetBoundOwnerSlot()];
}
} // namespace

AdapterStatus GetAdapterCatalog(AdapterCatalog& outCatalog) noexcept
{
    AdapterCatalog catalog;
    const AdapterStatus status = backend::EnumerateAdapters(catalog);
    if (status == AdapterStatus::Ready)
    {
        outCatalog = catalog;
    }
    return status;
}

namespace internal
{
void SetAdapterRequest(const AdapterIdentity& adapter) noexcept
{
    GetAdapterRequest().IsRequested = adapter.IsAutomatic() == false;
    GetAdapterRequest().Identity = GetAdapterRequest().IsRequested == true ? adapter : AdapterIdentity{};
}

const AdapterIdentity* GetRequestedAdapterOrNull() noexcept
{
    return GetAdapterRequest().IsRequested == true ? &GetAdapterRequest().Identity : nullptr;
}

void ReportAdapterSelectionMessage(std::string_view message, StartupInfo* failureOrNull) noexcept
{
    if (failureOrNull != nullptr)
    {
        static_cast<void>(failureOrNull->AdapterSelectionMessage.TryAssign(message));
    }
    LUDUS_LOG_WARN(LOG_RHI, "{}", message);
}

void ReportAmbiguousAdapter(const AdapterDriverInfo& first,
                            const AdapterDriverInfo& second,
                            StartupInfo* failureOrNull) noexcept
{
    constexpr std::string_view PREFIX = "The Vulkan selection matches multiple entries, including ";
    constexpr std::string_view SEPARATOR = " and ";
    constexpr std::string_view REPAIR = ". Refresh the adapter catalog and choose a distinct driver entry. "
                                        "If the entries are still indistinguishable, restrict Vulkan to one "
                                        "driver with VK_DRIVER_FILES and retry.";
    static_assert(PREFIX.size() + SEPARATOR.size() + REPAIR.size() + 2 * MAX_ADAPTER_NAME_BYTES <=
                  MAX_ADAPTER_SELECTION_MESSAGE_BYTES);
    constexpr std::string_view UNREPORTED = "(unreported driver)";
    foundation::StaticString<MAX_ADAPTER_SELECTION_MESSAGE_BYTES> message;
    static_cast<void>(message.TryAppend(PREFIX));
    static_cast<void>(message.TryAppend(first.Name.IsEmpty() == true ? UNREPORTED : first.Name.GetView()));
    static_cast<void>(message.TryAppend(SEPARATOR));
    static_cast<void>(message.TryAppend(second.Name.IsEmpty() == true ? UNREPORTED : second.Name.GetView()));
    static_cast<void>(message.TryAppend(REPAIR));
    ReportAdapterSelectionMessage(message.GetView(), failureOrNull);
}

void AssignAdapterName(std::string_view reported, AdapterName& outName) noexcept
{
    foundation::Utf8View name;
    usize errorOffset = 0;
    if (foundation::ValidateUtf8(reported, name, errorOffset) != foundation::StringStatus::Ok)
    {
        // Keep the well-formed prefix; the bytes before the first ill-formed sequence are valid UTF-8.
        const foundation::StringStatus status =
            foundation::ValidateUtf8(reported.substr(0, errorOffset), name, errorOffset);
        LUDUS_ASSERT(status == foundation::StringStatus::Ok);
        static_cast<void>(status);
    }
    bool isTruncated = false;
    outName.AssignTruncatedUtf8(name, isTruncated);
}

AdapterInfo* ReserveCatalogEntryOrNull(AdapterCatalog& inoutCatalog) noexcept
{
    ++inoutCatalog.ReportedCount;
    if (inoutCatalog.Count == MAX_CATALOG_ADAPTERS)
    {
        return nullptr;
    }
    AdapterInfo* entry = &inoutCatalog.Adapters[inoutCatalog.Count];
    ++inoutCatalog.Count;
    *entry = {};
    entry->Identity.Api = inoutCatalog.Api;
    return entry;
}
} // namespace internal
} // namespace ludus::graphics::rhi
