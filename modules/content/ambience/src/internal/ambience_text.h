#pragma once

// Bounded diagnostic text for ambience zones.

#include <ludus/foundation/base/core.h>

#include <ludus/content/ambience/ambience_zones.h>
#include <ludus/content/content.h>

#include <initializer_list>
#include <string_view>

namespace ludus::content::ambience
{
/// Append as much of value as fits without splitting a UTF-8 sequence.
void AppendAmbienceText(MessageText& inoutText, std::string_view value) noexcept;
/// Join texts into one bounded message.
[[nodiscard]] MessageText MakeAmbienceMessage(std::initializer_list<std::string_view> texts) noexcept;

/// Fill a diagnostic for a problem outside any zone. Always returns Invalid.
[[nodiscard]] AmbienceStatus FailAmbience(AmbienceDiagnostic& outDiagnostic,
                                          std::initializer_list<std::string_view> message,
                                          std::string_view repair) noexcept;
/// Fill a diagnostic for one zone field. Always returns Invalid.
[[nodiscard]] AmbienceStatus FailAmbienceZone(AmbienceDiagnostic& outDiagnostic,
                                              usize zoneIndex,
                                              const AmbienceZone& zone,
                                              AmbienceZoneProperty property,
                                              std::initializer_list<std::string_view> message,
                                              std::string_view repair) noexcept;
} // namespace ludus::content::ambience
