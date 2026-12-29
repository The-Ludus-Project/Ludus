#pragma once

// Checked prelude of every CPU render-graph kernel. The CPU builder (render_graph_cpu.py) force-includes this file
// before Slang's generated C++, whose bound-check macros are otherwise empty: an index outside a buffer, a raw
// buffer or a fixed array records a failure on the calling thread and reads or writes element zero instead. The
// host collects the failures after each group range and never publishes the outputs of a failed dispatch.
//
// Thanks to the Slang contributors, "Slang CPU Target Support" and slang-cpp-types-core.h (v2026.1.2, Apache-2.0
// WITH LLVM-exception, https://github.com/shader-slang/slang), for the overridable SLANG_BOUND_CHECK macros. This
// file defines those macros and copies no prelude code.
//
// The host C++ compiler that slangc finds compiles this file without any Ludus include path, so it uses the
// standard fixed-width names. See docs/architecture/render-graph-authoring.md#cpu-execution-of-a-graph.
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#if defined(_MSC_VER) && !defined(__clang__)
#    include <intrin.h>
#endif

#if defined(_WIN32)
#    define LUDUS_CPU_KERNEL_EXPORT extern "C" __declspec(dllexport)
#else
#    define LUDUS_CPU_KERNEL_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace ludus_cpu_kernel
{
// Mirrors CPU_BUFFER_GUARD_BYTES in render_graph_format/cpu_artifact.h.
static constexpr size_t BUFFER_GUARD_BYTES = 256;
static constexpr size_t RAW_WORD_MASK = 3;

// Fence-only shader operations do not rendezvous. Cross-group ordering still requires the
// underlying host fence even though lanes within a single workgroup run on the same worker.
inline void Fence() noexcept
{
#if defined(_MSC_VER) && !defined(__clang__)
    long word = 0;
    _InterlockedExchange(&word, 1);
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

inline uint32_t& GetFailures() noexcept
{
    static thread_local uint32_t failures = 0;
    return failures;
}

// Whether the fragment that the calling thread evaluates was discarded.
inline bool& GetDiscard() noexcept
{
    static thread_local bool isDiscarded = false;
    return isDiscarded;
}

// `discard` in a fragment kernel. The function keeps running, as a GPU helper lane does after a demotion.
inline void Discard() noexcept
{
    GetDiscard() = true;
}

// Returns whether the fragment was discarded, as a shader word, and starts the next fragment.
inline uint32_t TakeDiscard() noexcept
{
    const uint32_t isDiscarded = GetDiscard() == true ? 1u : 0u;
    GetDiscard() = false;
    return isDiscarded;
}

inline void RecordFailure() noexcept
{
    // A discarded fragment has no results. Its access already reads element zero, so `if (index >= count) discard;`
    // guards the accesses after it, as on a GPU.
    if (GetDiscard() == true)
    {
        return;
    }
    uint32_t& failures = GetFailures();
    failures += failures == UINT32_MAX ? 0u : 1u;
}

template <typename IndexType>
inline IndexType CheckIndex(IndexType index, size_t count) noexcept
{
    // A negative index converts to a value above every count.
    if (static_cast<size_t>(index) < count)
    {
        return index;
    }
    RecordFailure();
    return IndexType(0);
}

template <size_t ElementBytes>
inline size_t CheckByteAddress(size_t offset, size_t byteCount) noexcept
{
    static_assert(ElementBytes <= BUFFER_GUARD_BYTES, "a raw buffer element exceeds the host's guard padding");
    if ((offset & RAW_WORD_MASK) == 0 && ElementBytes <= byteCount && offset <= byteCount - ElementBytes)
    {
        return offset;
    }
    RecordFailure();
    return 0;
}

// Checked address of one word of a raw read/write buffer. BufferType is the prelude's RWByteAddressBuffer, which is
// declared after this file.
template <typename BufferType>
inline uint32_t* GetRawWord(const BufferType& buffer, uint32_t offset) noexcept
{
    const size_t checkedOffset = CheckByteAddress<sizeof(uint32_t)>(offset, buffer.sizeInBytes);
    return reinterpret_cast<uint32_t*>(reinterpret_cast<char*>(buffer.data) + checkedOffset);
}

// Slang passes a `__ref` operand as a pointer. Relaxed read-modify-write, matching HLSL's Interlocked functions. The
// conditional operations retry until the observed value is current.
template <typename ValueType>
inline bool TryReplace(ValueType* destination, ValueType& inoutExpected, ValueType value) noexcept
{
    static_assert(sizeof(ValueType) == sizeof(int32_t), "only 32-bit atomics are supported");
#if defined(_MSC_VER) && !defined(__clang__)
    const long observed = _InterlockedCompareExchange(reinterpret_cast<volatile long*>(destination),
                                                      static_cast<long>(value),
                                                      static_cast<long>(inoutExpected));
    const bool isReplaced = observed == static_cast<long>(inoutExpected);
    inoutExpected = static_cast<ValueType>(observed);
    return isReplaced;
#else
    return __atomic_compare_exchange_n(destination, &inoutExpected, value, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
#endif
}

template <typename ValueType>
inline ValueType AtomicLoad(ValueType* source) noexcept
{
    ValueType observed = 0;
    TryReplace(source, observed, observed);
    return observed;
}

template <typename ValueType, typename OperationType>
inline ValueType AtomicUpdate(ValueType* destination, OperationType operation) noexcept
{
    ValueType observed = AtomicLoad(destination);
    while (TryReplace(destination, observed, operation(observed)) == false)
    {
    }
    return observed;
}

template <typename ValueType>
inline ValueType AtomicAdd(ValueType* destination, ValueType value) noexcept
{
    // Unsigned arithmetic wraps, as the shader operation does for both signs.
    return AtomicUpdate(destination, [value](ValueType previous) {
        return static_cast<ValueType>(static_cast<uint32_t>(previous) + static_cast<uint32_t>(value));
    });
}
template <typename ValueType>
inline ValueType AtomicAnd(ValueType* destination, ValueType value) noexcept
{
    return AtomicUpdate(destination, [value](ValueType previous) { return static_cast<ValueType>(previous & value); });
}
template <typename ValueType>
inline ValueType AtomicOr(ValueType* destination, ValueType value) noexcept
{
    return AtomicUpdate(destination, [value](ValueType previous) { return static_cast<ValueType>(previous | value); });
}
template <typename ValueType>
inline ValueType AtomicXor(ValueType* destination, ValueType value) noexcept
{
    return AtomicUpdate(destination, [value](ValueType previous) { return static_cast<ValueType>(previous ^ value); });
}
template <typename ValueType>
inline ValueType AtomicMin(ValueType* destination, ValueType value) noexcept
{
    return AtomicUpdate(destination, [value](ValueType previous) { return previous < value ? previous : value; });
}
template <typename ValueType>
inline ValueType AtomicMax(ValueType* destination, ValueType value) noexcept
{
    return AtomicUpdate(destination, [value](ValueType previous) { return previous > value ? previous : value; });
}
template <typename ValueType>
inline ValueType AtomicExchange(ValueType* destination, ValueType value) noexcept
{
    return AtomicUpdate(destination, [value](ValueType) { return value; });
}
template <typename ValueType>
inline ValueType AtomicCompareExchange(ValueType* destination, ValueType comparison, ValueType value) noexcept
{
    TryReplace(destination, comparison, value);
    return comparison;
}
} // namespace ludus_cpu_kernel

// Returns the calling thread's checked access failures since the previous call and clears them.
LUDUS_CPU_KERNEL_EXPORT uint32_t LudusCpuTakeAccessFailures()
{
    uint32_t& failures = ludus_cpu_kernel::GetFailures();
    const uint32_t result = failures;
    failures = 0;
    return result;
}

#define SLANG_BOUND_CHECK(index, count) index = ::ludus_cpu_kernel::CheckIndex(index, count);
#define SLANG_BOUND_CHECK_FIXED_ARRAY(index, count) index = ::ludus_cpu_kernel::CheckIndex(index, count);
#define SLANG_BOUND_CHECK_BYTE_ADDRESS(index, elementBytes, byteCount)                                                 \
    index = ::ludus_cpu_kernel::CheckByteAddress<(elementBytes)>(index, byteCount);

// Only phased programs need a C++20 downstream compiler. Each range already runs on one FoundationThreading
// worker. Suspend its lanes cooperatively here so even a single worker can finish a whole workgroup.
#if defined(LUDUS_CPU_PHASED)
#    include <coroutine>
#    include <new>

namespace ludus_cpu_kernel
{
struct Lane final
{
    struct promise_type;
    using Handle = std::coroutine_handle<promise_type>;
    Handle State;

    struct promise_type final
    {
        uint32_t Site = 0;

        static void* operator new(size_t bytes) noexcept
        {
            constexpr size_t MAX_FRAME_BYTES = 32 * 1024;
            return bytes <= MAX_FRAME_BYTES ? ::operator new(bytes, std::nothrow) : nullptr;
        }

        static void operator delete(void* frame) noexcept
        {
            ::operator delete(frame);
        }
        static Lane get_return_object_on_allocation_failure() noexcept
        {
            return {};
        }
        Lane get_return_object() noexcept
        {
            return {Handle::from_promise(*this)};
        }
        std::suspend_always initial_suspend() noexcept
        {
            return {};
        }
        std::suspend_always final_suspend() noexcept
        {
            return {};
        }
        std::suspend_always yield_value(uint32_t site) noexcept
        {
            Site = site;
            return {};
        }
        void return_void() noexcept
        {
            Site = 0;
        }
        void unhandled_exception() noexcept
        {
            RecordFailure();
        }
    };
};

template <size_t Count>
struct Group final
{
    Lane Lanes[Count] = {};

    ~Group()
    {
        for (Lane lane : Lanes)
        {
            if (lane.State != nullptr)
            {
                lane.State.destroy();
            }
        }
    }

    void Run() noexcept
    {
        // All lanes must yield at the same static site in each phase, or all complete. Never resume a
        // finished lane, and release every frame on divergence, allocation failure or a failed check.
        for (;;)
        {
            uint32_t site = 0;
            for (size_t index = 0; index < Count; ++index)
            {
                const Lane::Handle state = Lanes[index].State;
                if (state == nullptr)
                {
                    RecordFailure();
                    return;
                }
                state.resume();
                if (GetFailures() != 0)
                {
                    return;
                }
                const uint32_t reached = state.promise().Site;
                if (index != 0 && site != reached)
                {
                    RecordFailure();
                    return;
                }
                site = reached;
            }
            if (site == 0)
            {
                return;
            }
            Fence();
        }
    }
};
} // namespace ludus_cpu_kernel
#endif
