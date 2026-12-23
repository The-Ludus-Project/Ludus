#pragma once

// Framed pipe protocol between a host and one preview worker. Every integer is little-endian. A frame
// is a fixed header and a bounded payload. The worker announces its plan once, then answers one
// evaluation at a time in request order. The host owns deadlines and ends a worker by killing it.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/borrowed_view.hpp>

#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/runtime/render_callbacks/callback.hpp>
#include <ludus/runtime/render_callbacks/registry.hpp>

namespace ludus::runtime::render_callbacks
{
/// First header word, "LRCB" in file order.
inline constexpr uint32 PROTOCOL_MAGIC = 0x4243524CU;
/// Incremented on any incompatible frame change. A mismatch rejects the worker.
inline constexpr uint32 PROTOCOL_VERSION = 1;
/// Packed header: magic, version, kind, operation, payload size (uint32 each) and run (uint64).
inline constexpr usize FRAME_HEADER_BYTES = 28;
/// Packed event before the inputs: reason (uint32), frame, view and render (uint64 each).
inline constexpr usize EVENT_BYTES = 28;
/// Packed values of one complete catalog, matching the tool's 16 KiB limit.
inline constexpr usize MAX_VALUE_BYTES = 16384;
/// Largest payload of any frame: every catalog value read twice, or a status and every output.
inline constexpr usize MAX_FRAME_PAYLOAD_BYTES = 2 * MAX_VALUE_BYTES + 2048;

/// Frame purpose. The header stores it as a uint32.
enum class FrameKind : uint8
{
    /// Worker to host, once: DIGEST_BYTES characters, then the operation count (uint32).
    Hello,
    /// Host to worker: the packed event, then the packed inputs.
    Evaluate,
    /// Worker to host: one TraceRecord of the named run.
    TraceRecord,
    /// Worker to host: the status of the named run, then its outputs when Ready.
    Result,
};

/// Number of FrameKind values.
inline constexpr usize FRAME_KIND_COUNT = 4;

/// Decoded frame header.
struct FrameHeader final
{
    /// Frame purpose.
    FrameKind Kind = FrameKind::Hello;
    /// Schedule position, zero for Hello.
    uint32 Operation = 0;
    /// Bytes following the header.
    uint32 PayloadBytes = 0;
    /// Host-issued evaluation identity, zero for Hello.
    uint64 Run = 0;
};

/// Result of inspecting received bytes.
enum class HeaderStatus : uint8
{
    /// More bytes are needed.
    Incomplete,
    /// The header is valid. Its payload may still be incomplete.
    Ready,
    /// Foreign, incompatible or oversized frame. End the connection.
    Invalid,
};

/// Decode a header from the start of bytes. Other results leave outHeader unchanged.
[[nodiscard]] HeaderStatus ReadFrameHeader(BorrowedView<const uint8> bytes, FrameHeader& outHeader) noexcept;
/// Encode a header into the first FRAME_HEADER_BYTES. False for insufficient storage or an oversized payload.
[[nodiscard]] bool WriteFrameHeader(const FrameHeader& header, BorrowedView<uint8> outBytes) noexcept;

/// Encode an event into the first EVENT_BYTES. The run travels in the header.
[[nodiscard]] bool WriteEvent(const Event& event, BorrowedView<uint8> outBytes) noexcept;
/// Decode an event from the first EVENT_BYTES. A failure leaves outEvent unchanged.
[[nodiscard]] bool ReadEvent(BorrowedView<const uint8> bytes, Event& outEvent) noexcept;

/// Encode a status prefix and return its size, or zero for insufficient storage.
[[nodiscard]] usize WriteStatus(const Status& status, BorrowedView<uint8> outBytes) noexcept;
/// Decode a status prefix and return its size, or zero for malformed bytes with outStatus unchanged.
[[nodiscard]] usize ReadStatus(BorrowedView<const uint8> bytes, Status& outStatus) noexcept;

/// Encode a trace record and return its size, or zero for insufficient storage.
[[nodiscard]] usize WriteTraceRecord(const TraceRecord& record, BorrowedView<uint8> outBytes) noexcept;
/// Decode exactly one trace record. A failure leaves outRecord unchanged.
[[nodiscard]] bool ReadTraceRecord(BorrowedView<const uint8> bytes, TraceRecord& outRecord) noexcept;

/// Serve evaluations over standard input and output until the host closes the pipe. Project writes to
/// stdout are redirected to stderr first, so they cannot corrupt a frame.
/// @return A process exit code: zero after an orderly close, nonzero for a protocol or pipe failure.
[[nodiscard]] int RunWorker(const Registry& registry) noexcept;
} // namespace ludus::runtime::render_callbacks
