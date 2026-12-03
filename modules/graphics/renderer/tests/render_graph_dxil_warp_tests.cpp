// The Windows Atmosphere and cloud DXIL suites draw on Microsoft's packaged WARP (Microsoft.Direct3D.WARP, pinned in
// cmake/EngineD3D12Agility.cmake). The hosted runners' system WARP hung or drew Atmosphere-lit opaque pixels black
// once the Atmosphere resolve shader grew past about 134 KB of DXIL (issue 2674). This case keeps those suites from
// silently falling back to the system copy.

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>

#include "render_graph_gpu_fixture.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <filesystem>
#include <system_error>

#include <windows.h>

using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing;

TEST_CASE("WARP draws with the packaged d3d10warp.dll staged beside the executable", "[render-graph][dxil]")
{
    if (std::getenv("LUDUS_TEST_REQUIRE_WARP") == nullptr)
    {
        SKIP("Set LUDUS_TEST_REQUIRE_WARP to check the packaged WARP");
    }
    // ludus_attach_d3d12_warp stages the package in WARP/, and the Direct3D 12 backend loads it before the device.
    const GraphGpuFixture fixture;
    const HMODULE warpOrNull = GetModuleHandleW(L"d3d10warp.dll");
    REQUIRE(warpOrNull != nullptr);
    constexpr DWORD MAX_PATH_UNITS = 1024;
    StaticArray<wchar_t, MAX_PATH_UNITS> executable{};
    StaticArray<wchar_t, MAX_PATH_UNITS> warp{};
    const DWORD executableUnits = GetModuleFileNameW(nullptr, executable.GetData(), MAX_PATH_UNITS);
    const DWORD warpUnits = GetModuleFileNameW(warpOrNull, warp.GetData(), MAX_PATH_UNITS);
    REQUIRE(executableUnits > 0);
    REQUIRE(executableUnits < MAX_PATH_UNITS);
    REQUIRE(warpUnits > 0);
    REQUIRE(warpUnits < MAX_PATH_UNITS);
    const std::filesystem::path loaded(warp.GetData());
    const std::filesystem::path staged =
        std::filesystem::path(executable.GetData()).parent_path() / L"WARP" / L"d3d10warp.dll";
    std::error_code error;
    CAPTURE(loaded.string(), staged.string());
    CHECK(std::filesystem::equivalent(loaded, staged, error) == true);
    CHECK(error.value() == 0);
}
