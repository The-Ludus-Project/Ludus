#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::foundation::profiling
{
/// Absolute hardware counts for one physical raster pass. Missing results carry zero
/// storage and a clear validity flag. A valid zero is a measured result.
struct GpuPassStatistics final
{
    /// Vertex shader executions, including any repeated work after vertex reuse.
    uint64 VertexInvocations = 0;
    /// Fragment or pixel shader executions, potentially including helper lanes.
    uint64 FragmentInvocations = 0;
    /// Samples surviving depth and stencil tests, independent of color writes.
    uint64 PassingSamples = 0;
    /// True when VertexInvocations was measured.
    bool HasVertexInvocations = false;
    /// True when FragmentInvocations was measured.
    bool HasFragmentInvocations = false;
    /// True when PassingSamples was measured precisely.
    bool HasPassingSamples = false;
};
} // namespace ludus::foundation::profiling
