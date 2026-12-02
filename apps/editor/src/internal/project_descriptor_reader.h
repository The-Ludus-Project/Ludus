#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/parsing/json.hpp>

namespace ludus::editor
{
[[nodiscard]] const char* GetNativeProjectProfileNames() noexcept;

enum class DescriptorReadStatus : foundation::uint8
{
    Ok,
    InvalidProject,
    UnsupportedVersion,
    OutOfMemory,
};

struct DescriptorReadResult final
{
    DescriptorReadStatus Status = DescriptorReadStatus::Ok;
    foundation::BorrowedView<const char> Field;
    const char* Message = "";
};

// The string and list views borrow the reader's JSON pool until its next Read or destruction.
struct ProjectDescriptorFields final
{
    foundation::uint32 Version = 0;
    bool IsCmake = false;
    foundation::BorrowedView<const char> Name;
    foundation::BorrowedView<const char> SourceDirectory;
    foundation::BorrowedView<const char> Preset;
    foundation::BorrowedView<const char> Target;
    foundation::BorrowedView<const char> WorkingDirectory;
    foundation::parsing::JsonValue Arguments;
    foundation::BorrowedView<const char> EngineVersion;
    foundation::parsing::JsonValue Components;
    foundation::parsing::JsonValue Features;
    foundation::BorrowedView<const char> TemplateId;
    foundation::uint64 TemplateVersion = 0;
};

class ProjectDescriptorReader final
{
public:
    // On failure no partial fields are published. A diagnostic field can borrow the reader's pool.
    [[nodiscard]] DescriptorReadResult Read(foundation::BorrowedView<const char> bytes) noexcept;
    [[nodiscard]] LUDUS_INLINE const ProjectDescriptorFields& GetFields() const noexcept
    {
        return mFields;
    }

private:
    foundation::parsing::JsonDocument mDocument;
    ProjectDescriptorFields mFields;
};
} // namespace ludus::editor
