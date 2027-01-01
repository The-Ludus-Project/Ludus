#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/strings/static_string.hpp>

#include <string_view>

// The per-launch record that the deployment job reads back (scripts/python/mobile_deploy_android.py), in the line
// format of apps/mobile/ios/launch_record.h. android_main's thread only.
namespace ludus::mobile
{
/// One line of `<tag> event=<name> pid=<pid> key=value...`. A value that does not fit is left out with its key.
class RecordLine final
{
public:
    /// @param tag Record family, such as LudusDemo.
    /// @param event Event name without spaces.
    RecordLine(std::string_view tag, std::string_view event) noexcept;
    /// Append a value. Only the last value of a line may contain spaces.
    RecordLine& Add(std::string_view key, std::string_view value) noexcept;
    RecordLine& Add(std::string_view key, foundation::uint64 value) noexcept;
    [[nodiscard]] std::string_view GetText() const noexcept;

private:
    static constexpr foundation::usize MAX_LINE_BYTES = 2048;
    foundation::StaticString<MAX_LINE_BYTES> mText;
};

/// Start a fresh record in an existing directory, replacing the previous launch's.
void OpenLaunchRecord(std::string_view directory, std::string_view fileName, foundation::usize maximumBytes) noexcept;
/// Append one line and send it to logcat. A record that reaches its limit stops growing.
void WriteLaunchRecord(const RecordLine& line) noexcept;
void CloseLaunchRecord() noexcept;
/// Write the LudusDeploy line naming this process, the stamped build and the launch nonce. Both are lowercase
/// hexadecimal; anything else is recorded as "none".
void WriteDeploymentLaunch(std::string_view build, std::string_view launch) noexcept;
} // namespace ludus::mobile
