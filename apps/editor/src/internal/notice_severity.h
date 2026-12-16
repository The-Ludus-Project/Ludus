#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::editor
{
/// How much a notification asks of the person, shared by every banner and status indicator so that one colour,
/// icon and tone always mean the same thing. The words carry the meaning; the colour only reinforces it.
enum class NoticeSeverity : foundation::uint8
{
    /// Progress or a routine update: nothing is broken.
    Info,
    /// The last step worked.
    Success,
    /// Something is incomplete and a task will not work until it is fixed, but editing is unaffected.
    Warning,
    /// Something is broken and the person has to change it.
    Error,
};
} // namespace ludus::editor
