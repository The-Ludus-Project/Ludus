#include "internal/ambience_text.h"

#include <ludus/foundation/strings/utf8.hpp>

namespace ludus::content::ambience
{
void AppendAmbienceText(MessageText& inoutText, std::string_view value) noexcept
{
    usize room = MAX_MESSAGE_BYTES - inoutText.Length;
    foundation::Utf8View text;
    usize errorOffset = 0;
    if (value.size() > room && foundation::ValidateUtf8(value, text, errorOffset) == foundation::StringStatus::Ok)
    {
        room = foundation::FindPrecedingUtf8Boundary(text, room);
    }
    for (const char character : value.substr(0, room))
    {
        inoutText.Data[inoutText.Length] = character;
        ++inoutText.Length;
    }
    inoutText.Data[inoutText.Length] = '\0';
}

MessageText MakeAmbienceMessage(std::initializer_list<std::string_view> texts) noexcept
{
    MessageText message{};
    for (const std::string_view text : texts)
    {
        AppendAmbienceText(message, text);
    }
    return message;
}

AmbienceStatus FailAmbience(AmbienceDiagnostic& outDiagnostic,
                            std::initializer_list<std::string_view> message,
                            std::string_view repair) noexcept
{
    outDiagnostic = {};
    outDiagnostic.Message = MakeAmbienceMessage(message);
    outDiagnostic.Repair = MakeAmbienceMessage({repair});
    return AmbienceStatus::Invalid;
}

AmbienceStatus FailAmbienceZone(AmbienceDiagnostic& outDiagnostic,
                                usize zoneIndex,
                                const AmbienceZone& zone,
                                AmbienceZoneProperty property,
                                std::initializer_list<std::string_view> message,
                                std::string_view repair) noexcept
{
    const AmbienceStatus status = FailAmbience(outDiagnostic, message, repair);
    outDiagnostic.HasZone = true;
    outDiagnostic.ZoneIndex = zoneIndex;
    outDiagnostic.Zone = zone.Id;
    outDiagnostic.HasProperty = true;
    outDiagnostic.Property = property;
    return status;
}
} // namespace ludus::content::ambience
