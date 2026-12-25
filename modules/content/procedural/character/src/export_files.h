#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/logging/category.hpp>

#include <ludus/content/content.h>

#include <string_view>

// Input files of ludus_export_human, shared by its appearance and hair stages.

namespace ludus::content::procedural
{
inline constexpr foundation::logging::LogCategory HUMAN_LOG{"Human"};

/// Borrow loaded bytes.
LUDUS_INLINE foundation::BorrowedView<const uint8> Borrow(const Bytes& bytes) noexcept
{
    return {bytes.Data().data(), bytes.Data().size()};
}

/// @brief Read a required input and report how to supply it when it cannot be read.
[[nodiscard]] bool
TryLoadExportFile(const char* directory, std::string_view path, usize limit, Bytes& outBytes) noexcept;

/// @brief Read every declared file that exists.
///
/// A missing file is not an error here: the cook reports it when the recipe needs it.
/// @param outContents One entry per file; outIsPresent tells which were read.
/// @return False after reporting an unreadable or oversized file or an allocation failure.
[[nodiscard]] bool TryLoadDeclaredFiles(const char* directory,
                                        const foundation::Array<ResourcePath>& files,
                                        usize limit,
                                        foundation::Array<Bytes>& outContents,
                                        foundation::Array<bool>& outIsPresent) noexcept;
} // namespace ludus::content::procedural
