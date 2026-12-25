#include "export_files.h"

#include <ludus/foundation/logging/log_format.hpp>

namespace ludus::content::procedural
{
bool TryLoadExportFile(const char* directory, std::string_view path, usize limit, Bytes& outBytes) noexcept
{
    if (ReadFile(directory, path, limit, outBytes) == Status::Ok)
    {
        return true;
    }
    LUDUS_LOG_ERROR(HUMAN_LOG,
                    "Could not read {}/{}. Give a path relative to {} to a regular file of up to {} bytes.",
                    directory,
                    path,
                    directory,
                    limit);
    return false;
}

bool TryLoadDeclaredFiles(const char* directory,
                          const foundation::Array<ResourcePath>& files,
                          usize limit,
                          foundation::Array<Bytes>& outContents,
                          foundation::Array<bool>& outIsPresent) noexcept
{
    if (outContents.TryResize(files.GetSize()) == false || outIsPresent.TryResize(files.GetSize()) == false)
    {
        LUDUS_LOG_ERROR(HUMAN_LOG, "Free memory before loading the declared files again.");
        return false;
    }
    for (usize i = 0; i < files.GetSize(); ++i)
    {
        const Status read = ReadFile(directory, files[i].View(), limit, outContents[i]);
        outIsPresent[i] = read == Status::Ok;
        if (read != Status::Ok && read != Status::NotFound)
        {
            LUDUS_LOG_ERROR(HUMAN_LOG,
                            "Could not read {}/{}. Check that it is a regular file of up to {} bytes.",
                            directory,
                            files[i].View(),
                            limit);
            return false;
        }
    }
    return true;
}
} // namespace ludus::content::procedural
