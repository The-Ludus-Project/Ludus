#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/filesystem/persistence.hpp>

#include <string_view>

#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

// Thanks to the Linux man-pages project, mkdir(2), for the umask, symlink and
// EEXIST rules of descriptor-relative creation. Independently implemented.
// https://man7.org/linux/man-pages/man2/mkdir.2.html
namespace ludus::foundation::filesystem
{
namespace
{
constexpr mode_t DIRECTORY_MODE = S_IRWXU | S_IRWXG | S_IRWXO;
constexpr int OPEN_FLAGS = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
using Component = StaticArray<char, MAX_PATH_BYTES + 1>;

Result MakeFailure(int error) noexcept
{
    Status code = Status::IoError;
    if (error == ENOENT)
    {
        code = Status::NotFound;
    }
    else if (error == EACCES || error == EPERM || error == ELOOP || error == EROFS)
    {
        code = Status::AccessDenied;
    }
    else if (error == ENOTDIR || error == ENAMETOOLONG)
    {
        code = Status::InvalidArgument;
    }
    return {code, static_cast<int32>(error)};
}

int OpenDirectory(int parent, const char* name, int flags) noexcept
{
    int descriptor;
    do
    {
        descriptor = ::openat(parent, name, flags);
    } while (descriptor < 0 && errno == EINTR);
    return descriptor;
}

template <usize Capacity>
void CopyName(std::string_view name, StaticArray<char, Capacity>& outName) noexcept
{
    for (usize i = 0; i < name.size(); ++i)
    {
        outName[i] = name[i];
    }
    outName[name.size()] = '\0';
}

// Returns an owned descriptor or a negative value with errno set.
int EnterDirectory(int parent, const char* name) noexcept
{
    const int existing = OpenDirectory(parent, name, OPEN_FLAGS | O_NOFOLLOW);
    if (existing >= 0 || errno != ENOENT)
    {
        return existing;
    }
    // Another writer may create the same component between these calls.
    if (::mkdirat(parent, name, DIRECTORY_MODE) != 0 && errno != EEXIST)
    {
        return -1;
    }
    return OpenDirectory(parent, name, OPEN_FLAGS | O_NOFOLLOW);
}
} // namespace

Result CreateDirectories(std::string_view nativeRoot, std::string_view relativePath) noexcept
{
    if (nativeRoot.empty() == true || nativeRoot.size() > MAX_ROOT_BYTES ||
        nativeRoot.find('\0') != std::string_view::npos || ValidPath(relativePath) == false)
    {
        return {Status::InvalidArgument};
    }
    StaticArray<char, MAX_ROOT_BYTES + 1> root;
    CopyName(nativeRoot, root);
    int directory = OpenDirectory(AT_FDCWD, root.GetData(), OPEN_FLAGS);
    if (directory < 0)
    {
        return MakeFailure(errno);
    }
    usize begin = 0;
    while (begin <= relativePath.size())
    {
        const usize slash = relativePath.find('/', begin);
        const usize end = slash == std::string_view::npos ? relativePath.size() : slash;
        Component name;
        CopyName(relativePath.substr(begin, end - begin), name);
        const int next = EnterDirectory(directory, name.GetData());
        const int error = next < 0 ? errno : 0;
        (void)::close(directory);
        if (next < 0)
        {
            return MakeFailure(error);
        }
        directory = next;
        begin = end + 1;
    }
    (void)::close(directory);
    return {};
}
} // namespace ludus::foundation::filesystem
