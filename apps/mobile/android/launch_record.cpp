#include "launch_record.hpp"

#include "../host_time.hpp"

#include <ludus/foundation/base/version.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <android/log.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace ludus::mobile
{
namespace
{
using namespace foundation;
constexpr usize MAX_RECORD_PATH_BYTES = 1023;
constexpr usize MAX_DEPLOYMENT_TOKEN_CHARACTERS = 64;
constexpr usize MAX_DECIMAL_DIGITS = 20;
constexpr uint64 DECIMAL_BASE = 10;

int gRecordFile = -1;
usize gRemainingBytes = 0;

[[nodiscard]] std::string_view AdmitToken(std::string_view token) noexcept
{
    bool isValid = token.empty() == false && token.size() <= MAX_DEPLOYMENT_TOKEN_CHARACTERS;
    for (const char character : token)
    {
        isValid = isValid == true && ((character >= '0' && character <= '9') || (character >= 'a' && character <= 'f'));
    }
    return isValid == true ? token : std::string_view{"none"};
}
} // namespace

RecordLine::RecordLine(std::string_view tag, std::string_view event) noexcept
{
    static_cast<void>(mText.TryAppend(tag));
    static_cast<void>(Add("event", event).Add("pid", static_cast<uint64>(getpid())));
}

RecordLine& RecordLine::Add(std::string_view key, std::string_view value) noexcept
{
    if (mText.GetView().size() + key.size() + value.size() + 2 <= MAX_LINE_BYTES)
    {
        static_cast<void>(mText.TryAppend(" "));
        static_cast<void>(mText.TryAppend(key));
        static_cast<void>(mText.TryAppend("="));
        static_cast<void>(mText.TryAppend(value));
    }
    return *this;
}

RecordLine& RecordLine::Add(std::string_view key, uint64 value) noexcept
{
    StaticArray<char, MAX_DECIMAL_DIGITS> digits{};
    usize first = digits.GetSize();
    do
    {
        digits[--first] = static_cast<char>('0' + value % DECIMAL_BASE);
        value /= DECIMAL_BASE;
    } while (value != 0);
    return Add(key, std::string_view{digits.GetData() + first, digits.GetSize() - first});
}

std::string_view RecordLine::GetText() const noexcept
{
    return mText.GetView();
}

void CloseLaunchRecord() noexcept
{
    if (gRecordFile >= 0)
    {
        close(gRecordFile);
        gRecordFile = -1;
    }
}

void OpenLaunchRecord(std::string_view directory, std::string_view fileName, usize maximumBytes) noexcept
{
    CloseLaunchRecord();
    StaticString<MAX_RECORD_PATH_BYTES> path;
    if (path.TryAppend(directory) == StringStatus::Ok && path.TryAppend("/") == StringStatus::Ok &&
        path.TryAppend(fileName) == StringStatus::Ok)
    {
        gRecordFile = open(path.GetData(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, S_IRUSR | S_IWUSR);
    }
    gRemainingBytes = maximumBytes;
}

void WriteLaunchRecord(const RecordLine& line) noexcept
{
    const std::string_view text = line.GetText();
    __android_log_print(ANDROID_LOG_INFO, "LudusPlayer", "%.*s", static_cast<int>(text.size()), text.data());
    if (gRecordFile < 0)
    {
        return;
    }
    // One bounded diagnostic file per launch. Never append across runs.
    if (text.size() + 1 > gRemainingBytes ||
        write(gRecordFile, text.data(), text.size()) != static_cast<isize>(text.size()) ||
        write(gRecordFile, "\n", 1) != 1)
    {
        CloseLaunchRecord();
        return;
    }
    gRemainingBytes -= text.size() + 1;
}

void WriteDeploymentLaunch(std::string_view build, std::string_view launch) noexcept
{
    RecordLine line{"LudusDeploy", "launch"};
    WriteLaunchRecord(line.Add("ms", ReadWallMilliseconds())
                          .Add("build", AdmitToken(build))
                          .Add("launch", AdmitToken(launch))
                          .Add("revision", foundation::git_revision()));
}
} // namespace ludus::mobile
