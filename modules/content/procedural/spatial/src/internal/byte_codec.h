#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/content.h>
#include <ludus/content/procedural/core/generation_bytes.h>

#include <bit>
#include <string_view>

namespace ludus::content::procedural::detail
{
inline void WriteFloat32(GenerationByteWriter& inoutWriter, foundation::float32 value) noexcept
{
    inoutWriter.WriteUInt32(std::bit_cast<uint32>(value));
}

inline void WriteFloat64(GenerationByteWriter& inoutWriter, foundation::float64 value) noexcept
{
    inoutWriter.WriteUInt64(std::bit_cast<uint64>(value));
}

[[nodiscard]] inline foundation::float32 ReadFloat32(GenerationByteReader& inoutReader) noexcept
{
    return std::bit_cast<foundation::float32>(inoutReader.ReadUInt32());
}

[[nodiscard]] inline foundation::float64 ReadFloat64(GenerationByteReader& inoutReader) noexcept
{
    return std::bit_cast<foundation::float64>(inoutReader.ReadUInt64());
}

inline void WriteVector3(GenerationByteWriter& inoutWriter, const foundation::math::Vector3& value) noexcept
{
    WriteFloat32(inoutWriter, value.X);
    WriteFloat32(inoutWriter, value.Y);
    WriteFloat32(inoutWriter, value.Z);
}

[[nodiscard]] inline foundation::math::Vector3 ReadVector3(GenerationByteReader& inoutReader) noexcept
{
    foundation::math::Vector3 result;
    result.X = ReadFloat32(inoutReader);
    result.Y = ReadFloat32(inoutReader);
    result.Z = ReadFloat32(inoutReader);
    return result;
}

inline void WriteVector3d(GenerationByteWriter& inoutWriter, const foundation::math::Vector3d& value) noexcept
{
    WriteFloat64(inoutWriter, value.X);
    WriteFloat64(inoutWriter, value.Y);
    WriteFloat64(inoutWriter, value.Z);
}

[[nodiscard]] inline foundation::math::Vector3d ReadVector3d(GenerationByteReader& inoutReader) noexcept
{
    foundation::math::Vector3d result;
    result.X = ReadFloat64(inoutReader);
    result.Y = ReadFloat64(inoutReader);
    result.Z = ReadFloat64(inoutReader);
    return result;
}

inline void WriteQuaternion(GenerationByteWriter& inoutWriter, const foundation::math::Quaternion& value) noexcept
{
    WriteFloat32(inoutWriter, value.X);
    WriteFloat32(inoutWriter, value.Y);
    WriteFloat32(inoutWriter, value.Z);
    WriteFloat32(inoutWriter, value.W);
}

[[nodiscard]] inline foundation::math::Quaternion ReadQuaternion(GenerationByteReader& inoutReader) noexcept
{
    foundation::math::Quaternion result;
    result.X = ReadFloat32(inoutReader);
    result.Y = ReadFloat32(inoutReader);
    result.Z = ReadFloat32(inoutReader);
    result.W = ReadFloat32(inoutReader);
    return result;
}

inline void SetMessage(MessageText& outMessage, std::string_view text) noexcept
{
    const usize clamped = text.size() < MAX_MESSAGE_BYTES ? text.size() : MAX_MESSAGE_BYTES;
    (void)outMessage.Set(text.substr(0, clamped));
}

/// Appends decimal unsigned integer digits into a bounded MessageText without CRT printf or std::format.
inline void AppendUInt(MessageText& inoutMessage, uint64 value) noexcept
{
    constexpr usize MAX_DECIMAL_DIGITS = 20;
    constexpr uint64 DECIMAL_BASE = 10;
    char digits[MAX_DECIMAL_DIGITS]{};
    usize count = 0;
    if (value == 0)
    {
        digits[count] = '0';
        ++count;
    }
    else
    {
        uint64 remaining = value;
        while (remaining > 0 && count < MAX_DECIMAL_DIGITS)
        {
            digits[count] = static_cast<char>('0' + (remaining % DECIMAL_BASE));
            remaining /= DECIMAL_BASE;
            ++count;
        }
    }
    for (usize i = count; i > 0; --i)
    {
        if (inoutMessage.Length >= MAX_MESSAGE_BYTES)
        {
            break;
        }
        inoutMessage.Data[inoutMessage.Length] = digits[i - 1];
        ++inoutMessage.Length;
    }
    inoutMessage.Data[inoutMessage.Length] = '\0';
}

inline void AppendText(MessageText& inoutMessage, std::string_view text) noexcept
{
    for (usize i = 0; i < text.size(); ++i)
    {
        if (inoutMessage.Length >= MAX_MESSAGE_BYTES)
        {
            break;
        }
        inoutMessage.Data[inoutMessage.Length] = text[i];
        ++inoutMessage.Length;
    }
    inoutMessage.Data[inoutMessage.Length] = '\0';
}
} // namespace ludus::content::procedural::detail
