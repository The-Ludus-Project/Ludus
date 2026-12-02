#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::editor
{
// The adapter observes the destination while holding its publication lock. An
// unreadable destination must never be represented as missing.
enum class DestinationState : foundation::uint8
{
    Missing,
    Readable,
    Unreadable,
};

enum class DocumentSaveStatus : foundation::uint8
{
    Saved,
    Appeared,
    Deleted,
    Changed,
    Unreadable,
    WriteFailed,
};

// Publish a validated, captured snapshot only against its expected revision.
// Identity is an exact byte sequence or a digest. A null expectation is a
// create-only save. The adapter holds the lock through its atomic write and owns
// all filesystem effects. Callers acknowledge the captured snapshot on Saved.
template <typename Identity, typename Publish>
[[nodiscard]] DocumentSaveStatus PublishDocumentSave(const Identity* expectedOrNull,
                                                     DestinationState destination,
                                                     const Identity& observed,
                                                     Publish publish)
{
    if (destination == DestinationState::Unreadable)
    {
        return DocumentSaveStatus::Unreadable;
    }
    if (expectedOrNull == nullptr && destination != DestinationState::Missing)
    {
        return DocumentSaveStatus::Appeared;
    }
    if (expectedOrNull != nullptr)
    {
        if (destination == DestinationState::Missing)
        {
            return DocumentSaveStatus::Deleted;
        }
        if (observed != *expectedOrNull)
        {
            return DocumentSaveStatus::Changed;
        }
    }
    return publish() == true ? DocumentSaveStatus::Saved : DocumentSaveStatus::WriteFailed;
}
} // namespace ludus::editor
