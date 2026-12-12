// Thanks to Arseny Kapoulkine and volk contributors, "volk: Meta loader for Vulkan API"
// (MIT), README sections "Building" and "Basic usage": https://github.com/zeux/volk
// The RHI follows its header-only method: this one translation unit defines
// VOLK_IMPLEMENTATION, nothing builds volk.c, and neither volk::volk nor the Vulkan
// loader library is linked, so no Vulkan prototype conflicts with volk's pointers.
// Since R14c, owned devices dispatch through loader trampolines rather than the
// per-device tables in volk's "Optimizing device calls"; #3213 tracks measuring that
// cost before changing it.
// Compile Volk once with the same private platform definitions as the RHI.
#define VOLK_IMPLEMENTATION
#include <volk.h>
