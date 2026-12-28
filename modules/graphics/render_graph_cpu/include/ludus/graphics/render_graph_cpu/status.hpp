#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::graphics::render_graph_cpu
{
/// @brief Result of every fallible CPU render-graph operation.
///
/// A failing status publishes nothing: resource versions, exports and output parameters keep their previous contents.
/// When several inputs are invalid, callers should not rely on which failure is reported first.
enum class CpuGraphStatus : foundation::uint8
{
    Success,            ///< The complete result was published.
    InvalidArgument,    ///< An invalid view, limit, extent or description was supplied.
    NotInitialized,     ///< The store, kernel or executor has no successful initialization.
    AlreadyInitialized, ///< Initialize was called twice; the existing state is unchanged.
    InvalidResource,    ///< A resource handle is unknown, stale or of the wrong kind.
    InvalidVersion,     ///< A version was never produced, was already recycled, or is written out of order.
    InvalidLayout,      ///< A serialized kernel layout is malformed or was built for another adapter or pointer width.
    IncompatibleKernel, ///< A dispatch names a different layout digest or stage than its kernel, or a draw's vertex
                        ///< outputs do not provide a fragment input.
    InvalidBinding,     ///< A binding's count, kind, access, range, stride, format or alias disagrees with the kernel,
                        ///< or an attachment, vertex stream or index range is unusable.
    InvalidDispatch,    ///< A group range is empty, exceeds its limit or overflows a shader invocation index, or a
                        ///< viewport or vertex count is invalid.
    BudgetExceeded,     ///< A resource, version, pass or byte limit would be exceeded.
    OutOfMemory,        ///< The allocation domain could not provide host storage.
    AccessViolation,    ///< A kernel indexed outside a buffer, raw buffer or fixed array, or a draw's index or
                        ///< vertex lies outside its stream.
    UnsupportedOperation, ///< A kernel used a texture operation without a CPU definition, such as implicit derivatives.
    Cancelled,            ///< The caller's cancellation request was observed between group ranges, vertex
                          ///< chunks, tiles or passes.
    JobSystemUnavailable, ///< The job system is uninitialized or busy, or Execute was called from inside a job.
    Busy,                 ///< The resource still has leased versions.
};
} // namespace ludus::graphics::render_graph_cpu
