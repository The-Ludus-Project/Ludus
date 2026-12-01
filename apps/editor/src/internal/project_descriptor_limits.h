#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::editor
{
using foundation::usize;
// Documented size limits (design section 4). Centralized so C++ and Python
// validation cannot drift (both consume the shared fixtures).
namespace limits
{
inline constexpr usize MAX_FILE_BYTES = usize{64} * 1024u;
inline constexpr usize MAX_NAME_BYTES = 128u;
inline constexpr usize MAX_PATH_BYTES = 4096u;
inline constexpr usize MAX_TARGET_BYTES = 256u;
inline constexpr usize MAX_ARGUMENT_COUNT = 64u;
inline constexpr usize MAX_ARGUMENT_BYTES = 4096u;
inline constexpr usize MAX_ARGUMENTS_TOTAL_BYTES = usize{32} * 1024u;
// Version-2 additions (kept equal to ludus_tools.descriptor).
inline constexpr usize MAX_VERSION_BYTES = 128u;
inline constexpr usize MAX_COMPONENT_COUNT = 64u;
inline constexpr usize MAX_COMPONENT_BYTES = 128u;
inline constexpr usize MAX_FEATURE_COUNT = 64u;
inline constexpr usize MAX_FEATURE_BYTES = 128u;
inline constexpr usize MAX_TEMPLATE_ID_BYTES = 128u;
} // namespace limits
} // namespace ludus::editor
