#include <ludus/foundation/base/version.hpp>
#include <ludus/foundation/time/time.hpp>

#include <ludus/audio/audio_types.h>

#include <string_view>

int main()
{
    const std::string_view status{ludus::audio::ToString(ludus::audio::Status::Ok)};
    return ludus::foundation::git_revision() == EXPECTED_REVISION && status == "Ok" &&
                   ludus::foundation::time::Now().Nanoseconds != 0
               ? 0
               : 1;
}
