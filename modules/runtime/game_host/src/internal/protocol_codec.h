#pragma once

// Bounded framing + minimal JSON codec for the play-session protocol
// (project-live-reload design 10). Frames contain scalar fields and one-level
// bounded arrays of flat property records, so a small codec is used instead
// of pulling a heavy JSON dependency into the Qt-free host. This is NOT a
// general JSON library; it accepts exactly the closed, versioned schema and
// rejects anything else as a protocol error.

#include <ludus/runtime/game_host/protocol.h>

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>

#include <initializer_list>
#include <span>
#include <string>
#include <string_view>

namespace ludus::runtime::game_host::protocol
{
using ludus::foundation::int64;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::usize;

// A decoded flat JSON object: ordered key/value pairs, values typed. Bounded in
// count and total size by the caller before use.
class Message final
{
public:
    void SetString(std::string_view key, std::string_view value);
    void SetUint(std::string_view key, uint64 value);
    void SetInt(std::string_view key, int64 value);
    void SetBool(std::string_view key, bool value);
    void SetRecords(std::string_view key, std::span<const Message> records);
    // Hex-encoded 64-bit id (fixed 16 lowercase hex chars) to avoid float loss.
    void SetHexId(std::string_view key, uint64 value);

    [[nodiscard]] bool GetString(std::string_view key, std::string& out) const;
    // The view borrows the field until this message is modified or destroyed.
    [[nodiscard]] bool GetStringView(std::string_view key, std::string_view& outValue) const noexcept;
    [[nodiscard]] bool GetUint(std::string_view key, uint64& out) const;
    [[nodiscard]] bool GetInt(std::string_view key, int64& out) const;
    [[nodiscard]] bool GetBool(std::string_view key, bool& out) const;
    [[nodiscard]] bool GetHexId(std::string_view key, uint64& out) const;
    [[nodiscard]] bool Has(std::string_view key) const;
    [[nodiscard]] bool HasOnly(std::initializer_list<std::string_view> keys) const noexcept;
    // Replaces outRecords on success. Malformed input or allocation failure
    // returns false and leaves outRecords unchanged.
    [[nodiscard]] bool GetRecords(std::string_view key, ludus::foundation::Array<Message>& outRecords) const;

    // Serialize to compact UTF-8 JSON (no trailing newline).
    [[nodiscard]] std::string Serialize() const;

    // Parse a compact JSON object. Returns false on any malformed input, a
    // non-object top level, deeper nesting, more than kMaxFields fields, or
    // field-storage allocation failure.
    [[nodiscard]] static bool Parse(std::string_view json, Message& out);

    [[nodiscard]] usize FieldCount() const noexcept
    {
        return Fields_.GetSize();
    }

private:
    enum class ValueType : ludus::foundation::uint8
    {
        String,
        Number,
        Bool,
        Records
    };
    struct Field
    {
        std::string Key;
        std::string Value; // raw: string text, decimal digits, or true/false
        ValueType Type = ValueType::String;
    };
    static constexpr usize kMaxFields = 32;
    void Set(Field field);
    [[nodiscard]] const Field* Find(std::string_view key) const;
    ludus::foundation::Array<Field> Fields_;
};

enum class CommandAdmission : ludus::foundation::uint8
{
    Unconditional,
    GenerationQuery,
    RetainedMutation
};

struct DecodedCommand
{
    CommandKind Kind = CommandKind::Status;
    CommandAdmission Admission = CommandAdmission::Unconditional;
    uint64 RequestId = 0;
    CommandStatus Status = CommandStatus::Ok;
    std::string_view Error;
};

[[nodiscard]] bool TryDecodeCommandKind(std::string_view name, CommandKind& outKind) noexcept;

// Command names are exact, case-sensitive literals. Require a string command first,
// then check protocol, request, session and epoch in that order (ProtocolError).
// A valid envelope with an unknown name or surplus fields gets InvalidRequest.
// Kind-specific mandatory fields and payload checks follow admission on the host thread.
//
// Ack releases a result, Stop latches shutdown, Hello enables Load, Load starts
// the selected generation, and Status reports state. These bypass the retained-mutation gate.
// ReadProperties is read-only and requires the current generation. Pause, Resume,
// Step, Reload, ApplyEdits, ReloadAsset, ScriptDebug and SetFastForward can change
// live state. The host checks terminal state, replay, request order and capacity
// before checking their expected generation. A partial script tick gates
// generation-scoped commands except ScriptDebug and AuthorizeDebugger, after the
// generation check. Editor Pause admits ScriptDebug only during such a tick.
// Thanks to George Fairbanks, "Build Stable Triangles", IEEE Software 42(6),
// pp. 112–115, Fig. 1, for pairing this contract with the native session cases.
// https://www.georgefairbanks.com/ieee-software-v42-n6-nov-dec-2025-build-stable-triangles
[[nodiscard]] DecodedCommand DecodeCommand(const Message& message, uint64 sessionId, uint64 projectEpoch) noexcept;

// Reject malformed/overlong UTF-8 and surrogate code points. Property strings
// reject NUL; the JSON codec permits an escaped NUL in an ordinary string.
[[nodiscard]] bool ValidUtf8(std::string_view text, bool allowNul = false) noexcept;

inline constexpr usize CONTROL_FRAME_PREFIX_BYTES = sizeof(uint32);

// Frame a serialized message with a 4-byte little-endian length prefix.
// Returns false if the payload exceeds kMaxControlFrameBytes or the frame
// cannot be allocated; outFrame is unchanged on failure.
[[nodiscard]] bool EncodeFrame(std::string_view payload, ludus::foundation::Array<ludus::foundation::uint8>& outFrame);

// Incremental frame reader over a byte stream. Appends bytes, then pops whole
// frames. Enforces the per-frame and backlog bounds; a violation, or failure to
// allocate the backlog, latches an error that the caller treats as a protocol
// failure (design 10).
class FrameReader final
{
public:
    void Append(const ludus::foundation::uint8* data, usize size);
    // Pop one complete frame payload if available. Returns true and fills out.
    [[nodiscard]] bool Next(std::string& outPayload);
    [[nodiscard]] bool Failed() const noexcept
    {
        return Failed_;
    }
    [[nodiscard]] usize Backlog() const noexcept
    {
        return Buffer_.GetSize();
    }

private:
    ludus::foundation::Array<ludus::foundation::uint8> Buffer_;
    bool Failed_ = false;
};
} // namespace ludus::runtime::game_host::protocol
