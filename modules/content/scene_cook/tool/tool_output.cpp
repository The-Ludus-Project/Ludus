#include "tool_output.h"

#include <ludus/foundation/base/config.h>

#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
#    include <io.h>
#else
#    include <unistd.h>
#endif

namespace ludus::tools::cook
{
void WriteAll(int descriptor, std::string_view text) noexcept
{
    while (text.empty() == false)
    {
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
        // The CRT writes at most INT_MAX bytes per call; stay well below it.
        constexpr foundation::usize MAX_WRITE_BYTES = foundation::usize{1} << 20;
        const foundation::usize request = text.size() < MAX_WRITE_BYTES ? text.size() : MAX_WRITE_BYTES;
        const int written = _write(descriptor, text.data(), static_cast<unsigned int>(request));
#else
        const ssize_t written = write(descriptor, text.data(), text.size());
#endif
        if (written <= 0)
        {
            return;
        }
        text.remove_prefix(static_cast<foundation::usize>(written));
    }
}
} // namespace ludus::tools::cook
