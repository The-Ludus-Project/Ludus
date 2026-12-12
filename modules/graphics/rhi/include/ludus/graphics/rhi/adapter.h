#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/graphics/rhi/rhi.h>

// R14a raw adapter catalog. The catalog reports what the native graphics API says
// about each adapter; it is separate from the enabled DeviceProfile, which alone
// governs admission. See docs/development/fullscreen-rendering.md, "Adapter
// catalog and selection (R14a)".
namespace ludus::graphics::rhi
{
/// Bytes in an AdapterIdentity: a Vulkan device UUID, or a little-endian Direct3D 12
/// LUID or Metal registry ID zero padded to this width.
inline constexpr ludus::foundation::usize ADAPTER_IDENTITY_BYTES = 16;
/// Maximum UTF-8 bytes kept from an adapter's reported name; longer names are
/// shortened at a code point boundary, and a name with ill-formed UTF-8 keeps only
/// the well-formed bytes before the first ill-formed sequence.
inline constexpr ludus::foundation::usize MAX_ADAPTER_NAME_BYTES = 255;
/// Maximum adapters one catalog holds; AdapterCatalog::ReportedCount shows truncation.
inline constexpr ludus::foundation::usize MAX_CATALOG_ADAPTERS = 16;

/// Bounded adapter name as reported by the graphics API.
using AdapterName = ludus::foundation::StaticString<MAX_ADAPTER_NAME_BYTES>;

/// Adapter class reported by the graphics API; Unknown when the API does not say.
enum class AdapterKind : ludus::foundation::uint8
{
    /// The API reports no class (Direct3D 12 hardware adapters, Vulkan "other").
    Unknown,
    /// A GPU sharing memory with the CPU (Vulkan integrated, Metal unified memory).
    Integrated,
    /// A GPU with its own memory, including removable external GPUs.
    Discrete,
    /// A virtualized GPU (Vulkan virtual).
    Virtual,
    /// A CPU implementation (Vulkan CPU, Direct3D 12 WARP).
    Software,
};

/// Driver implementation as reported by a graphics backend.
enum class AdapterDriverKind : ludus::foundation::uint8
{
    /// The backend did not report a driver ID.
    Unavailable = 0,
    /// AMD proprietary.
    AmdProprietary = 1,
    /// AMD open source (AMDVLK).
    AmdOpenSource = 2,
    /// Mesa RADV.
    MesaRadv = 3,
    /// NVIDIA proprietary.
    NvidiaProprietary = 4,
    /// Intel proprietary Windows.
    IntelProprietaryWindows = 5,
    /// Intel open-source Mesa.
    IntelOpenSourceMesa = 6,
    /// Imagination proprietary.
    ImaginationProprietary = 7,
    /// Qualcomm proprietary.
    QualcommProprietary = 8,
    /// Arm proprietary.
    ArmProprietary = 9,
    /// Google SwiftShader.
    GoogleSwiftShader = 10,
    /// Google Stadia proprietary.
    GoogleStadia = 11,
    /// Broadcom proprietary.
    BroadcomProprietary = 12,
    /// Mesa llvmpipe.
    MesaLlvmPipe = 13,
    /// MoltenVK.
    MoltenVk = 14,
    /// Core Avionics proprietary.
    CoreAvionicsProprietary = 15,
    /// Juice proprietary.
    JuiceProprietary = 16,
    /// VeriSilicon proprietary.
    VeriSiliconProprietary = 17,
    /// Mesa Turnip.
    MesaTurnip = 18,
    /// Mesa V3DV.
    MesaV3dv = 19,
    /// Mesa PanVK.
    MesaPanVk = 20,
    /// Samsung proprietary.
    SamsungProprietary = 21,
    /// Mesa Venus.
    MesaVenus = 22,
    /// Mesa Dozen.
    MesaDozen = 23,
    /// Mesa NVK.
    MesaNvk = 24,
    /// Imagination open-source Mesa.
    ImaginationOpenSourceMesa = 25,
    /// Mesa Honeykrisp.
    MesaHoneykrisp = 26,
    /// Vulkan Safety Critical emulation on Vulkan.
    VulkanSafetyCriticalEmulation = 27,
    /// Mesa Kosmickrisp.
    MesaKosmickrisp = 28,
    /// Mesa Gfxstream.
    MesaGfxstream = 29,
    /// Ape Soft.
    ApeSoft = 30,
    /// The backend reported a driver ID this build does not recognize.
    Unknown = 255,
};

/// Conformance test suite version reported by a graphics driver.
struct DriverConformanceVersion final
{
    /// Major CTS version.
    ludus::foundation::uint8 Major = 0;
    /// Minor CTS version.
    ludus::foundation::uint8 Minor = 0;
    /// Subminor CTS version.
    ludus::foundation::uint8 Subminor = 0;
    /// Patch CTS version.
    ludus::foundation::uint8 Patch = 0;
};

/// Driver properties copied from the native API. Metal, Direct3D 12 and browser builds
/// currently leave these fields unavailable.
struct AdapterDriverInfo final
{
    /// Recognized implementation; independent of device vendor and driver version.
    AdapterDriverKind Kind = AdapterDriverKind::Unavailable;
    /// Backend's stable implementation ID (VkDriverId on Vulkan), or zero if unavailable.
    ludus::foundation::uint32 NativeId = 0;
    /// API-reported driver name, or empty when unavailable. Uses the AdapterName UTF-8 bound.
    AdapterName Name{};
    /// API-reported driver information, or empty when unavailable. Uses the AdapterName UTF-8 bound.
    AdapterName Info{};
    /// Reported CTS version; unavailable when NativeId is zero.
    DriverConformanceVersion ConformanceVersion{};
};

/// @brief Stable identity of one adapter within one native backend; never a pointer.
///
/// Vulkan uses VkPhysicalDeviceIDProperties::deviceUUID and the stable VkDriverId
/// when reported. Direct3D 12 uses the adapter LUID (valid until reboot) and Metal
/// uses the MTLDevice registry ID. All-zero bytes mean the automatic choice.
struct AdapterIdentity final
{
    /// Backend whose API produced Bytes; an identity is never valid on another backend.
    Backend Api = Backend::Vulkan;
    /// Backend identity bytes; all zero selects the automatic adapter choice.
    ludus::foundation::StaticArray<ludus::foundation::uint8, ADAPTER_IDENTITY_BYTES> Bytes{};
    /// Vulkan driver ID. Zero selects by UUID alone for saved choices that predate
    /// driver reporting or for drivers that do not report an ID. Other backends use zero.
    ludus::foundation::uint32 DriverId = 0;

    /// True when every identity byte is zero, the automatic adapter choice.
    [[nodiscard]] LUDUS_INLINE bool IsAutomatic() const noexcept
    {
        for (const ludus::foundation::uint8 byte : Bytes)
        {
            if (byte != 0)
            {
                return false;
            }
        }
        return true;
    }
    /// Compare backend, bytes and driver ID exactly. Selection may resolve a legacy UUID-only request.
    [[nodiscard]] LUDUS_INLINE bool operator==(const AdapterIdentity&) const noexcept = default;
};

/// @brief Raw claims of one adapter as reported by the graphics API.
///
/// These values describe the adapter and driver. Admission, limits and
/// formats come only from DeviceInfo::Profile after a device is Ready; a large raw
/// value here never raises an enabled limit.
struct AdapterInfo final
{
    /// Stable identity to pass in DeviceDescription::Adapter.
    AdapterIdentity Identity{};
    /// API-reported name, for diagnostics and user choice; not unique or stable.
    AdapterName Name{};
    /// API-reported class.
    AdapterKind Kind = AdapterKind::Unknown;
    /// PCI vendor ID; zero when the API does not report one (Metal).
    ludus::foundation::uint32 VendorId = 0;
    /// PCI device ID; zero when the API does not report one (Metal).
    ludus::foundation::uint32 DeviceId = 0;
    /// Bytes the API reports for the adapter: Vulkan device-local heaps, Direct3D 12
    /// dedicated video memory, Metal's recommended working set. Not a budget.
    ludus::foundation::uint64 LocalMemoryBytes = 0;
    /// Raw 2D texture edge claim in texels; zero when unknown. Not an enabled limit.
    ludus::foundation::uint32 MaxTextureDimension2D = 0;
    /// True when the adapter meets this backend's minimum (Vulkan 1.1 with a graphics
    /// queue, Metal Mac2/Apple4 family, Direct3D 12 feature level 11.0). Required
    /// workloads may still reject it during device creation.
    bool HasBackendBaseline = false;
    /// Raw Vulkan driverVersion, encoded by the selected implementation. Zero means unavailable.
    ludus::foundation::uint32 DriverVersion = 0;
    /// Native implementation details when the backend exposes them.
    AdapterDriverInfo Driver{};
};

/// Bounded snapshot of the adapters one native backend reports, in API order.
struct AdapterCatalog final
{
    /// Backend that produced every entry.
    Backend Api = Backend::Vulkan;
    /// The first Count entries are valid; the rest are default values.
    ludus::foundation::StaticArray<AdapterInfo, MAX_CATALOG_ADAPTERS> Adapters{};
    /// Valid entries, at most MAX_CATALOG_ADAPTERS.
    ludus::foundation::usize Count = 0;
    /// Adapters the API reported; greater than Count when the catalog was truncated.
    ludus::foundation::usize ReportedCount = 0;
};

/// Result of an adapter catalog query.
enum class AdapterStatus : ludus::foundation::uint8
{
    /// The catalog was written; it may be empty.
    Ready,
    /// This build's backend has no adapter catalog (browser WebGPU/WebGL 2).
    Unsupported,
    /// The graphics API could not be loaded or enumerated.
    Failed,
};

/// @brief Enumerate this build's native adapters without starting a device.
///
/// Works with or without a live device session and never changes it: Vulkan reuses the
/// session instance or creates and destroys a temporary one, Direct3D 12 likewise a DXGI
/// factory, and Metal copies the system device list. Owner (main) thread only.
/// @param outCatalog Receives the catalog on Ready; preserved on every other result.
/// @return Ready, Unsupported on browser builds, or Failed when the API is unavailable.
[[nodiscard]] AdapterStatus GetAdapterCatalog(AdapterCatalog& outCatalog) noexcept;
} // namespace ludus::graphics::rhi
