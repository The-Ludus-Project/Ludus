#pragma once

// Two contrasting seasons with round numbers, shared by the EG5 tests.

#include <ludus/foundation/strings/static_string.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string_view>

namespace ludus::content::procedural::climate_test
{
inline constexpr foundation::usize MAX_PROFILE_TEXT_BYTES = 4096;
using ProfileText = foundation::StaticString<MAX_PROFILE_TEXT_BYTES>;

/// Winter wind blows from the north and summer wind from the west.
inline constexpr std::string_view PROFILE_TEXT = R"({
  "schema": 1,
  "name": "Test valley",
  "referenceHeight": 0,
  "temperaturePerKilometre": -6.5,
  "temperaturePerExposure": 6,
  "precipitationGainPerKilometre": 0.5,
  "windGainPerKilometre": 0.4,
  "seasons": [
    {
      "name": "Winter",
      "windFrom": 0,
      "states": [
        {"name": "Cold", "share": 3, "temperature": -12, "humidity": 0.7, "groundWind": 4, "cloudWind": 12,
         "cloudCoverage": 0.2, "cloudType": 0.1, "cloudDensity": 0.8, "fogExtinction": 0.0001,
         "fogScaleHeight": 100, "precipitation": 0},
        {"name": "Snow", "share": 1, "temperature": -8, "humidity": 0.9, "groundWind": 6, "cloudWind": 14,
         "cloudCoverage": 0.95, "cloudType": 0.2, "cloudDensity": 1.4, "fogExtinction": 0.001,
         "fogScaleHeight": 200, "precipitation": 1}
      ]
    },
    {
      "name": "Summer",
      "windFrom": 270,
      "states": [
        {"name": "Warm", "share": 1, "temperature": 22, "humidity": 0.5, "groundWind": 3, "cloudWind": 8,
         "cloudCoverage": 0.3, "cloudType": 0.7, "cloudDensity": 0.9, "fogExtinction": 0.0001,
         "fogScaleHeight": 100, "precipitation": 0},
        {"name": "Storm", "share": 1, "temperature": 19, "humidity": 0.85, "groundWind": 9, "cloudWind": 15,
         "cloudCoverage": 0.9, "cloudType": 1, "cloudDensity": 2, "fogExtinction": 0.0003,
         "fogScaleHeight": 150, "precipitation": 10}
      ]
    }
  ]
})";

/// The text with the first occurrence of original replaced.
[[nodiscard]] inline ProfileText
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the text, then what to find and what to put there.
ReplaceText(std::string_view text, std::string_view original, std::string_view replacement)
{
    const std::string_view::size_type position = text.find(original);
    REQUIRE(position != std::string_view::npos);
    ProfileText result;
    REQUIRE(result.TryAppend(text.substr(0, position)) == foundation::StringStatus::Ok);
    REQUIRE(result.TryAppend(replacement) == foundation::StringStatus::Ok);
    REQUIRE(result.TryAppend(text.substr(position + original.size())) == foundation::StringStatus::Ok);
    return result;
}
} // namespace ludus::content::procedural::climate_test
