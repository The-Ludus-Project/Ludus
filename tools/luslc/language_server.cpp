// The stdio transport of the LUSL language service: `Content-Length` framed messages, as the Language
// Server Protocol's "Base Protocol" defines them
// (https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/).

#include "language_server.hpp"

#include "support.hpp"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>

namespace ludus::tools::luslc
{
namespace
{
/// Largest header block of one message.
constexpr usize MAX_HEADER_BYTES = 8192;
/// Bytes read from standard input per call.
constexpr usize READ_CHUNK_BYTES = 65536;

[[nodiscard]] std::string_view GetView(const Array<char>& text) noexcept
{
    return std::string_view(text.GetData(), text.GetSize());
}

/// Writes framed messages to standard output.
class StandardOutputSink final : public MessageSink
{
public:
    void Write(std::string_view body) noexcept override
    {
        Line header;
        header.Append("Content-Length: ");
        header.AppendUnsigned(body.size());
        header.Append("\r\n\r\n");
        (void)WriteAll(STANDARD_OUTPUT, header.GetView());
        (void)WriteAll(STANDARD_OUTPUT, body);
    }
};

/// Reads framed messages from standard input.
class StandardInputReader final
{
public:
    /// Read one `Content-Length` framed message body; false at the end of input or for a bad frame.
    [[nodiscard]] bool ReadMessage(Array<char>& outBody) noexcept
    {
        constexpr std::string_view SEPARATOR = "\r\n\r\n";
        constexpr std::string_view LENGTH_HEADER = "Content-Length:";
        usize headerEnd = std::string_view::npos;
        while ((headerEnd = GetView(mInput).find(SEPARATOR)) == std::string_view::npos)
        {
            if (mInput.GetSize() > MAX_HEADER_BYTES || fill() == false)
            {
                return false;
            }
        }
        const std::string_view headers = GetView(mInput).substr(0, headerEnd);
        const usize field = headers.find(LENGTH_HEADER);
        if (field == std::string_view::npos)
        {
            return false;
        }
        usize length = 0;
        bool hasDigit = false;
        for (usize i = field + LENGTH_HEADER.size(); i < headers.size() && headers[i] != '\r'; ++i)
        {
            if (headers[i] >= '0' && headers[i] <= '9')
            {
                length = length * DECIMAL_BASE + static_cast<usize>(headers[i] - '0');
                hasDigit = true;
                if (length > MAX_MESSAGE_BYTES)
                {
                    return false;
                }
            }
        }
        const usize start = headerEnd + SEPARATOR.size();
        while (hasDigit == true && mInput.GetSize() < start + length)
        {
            if (fill() == false)
            {
                return false;
            }
        }
        outBody.Clear();
        if (hasDigit == false ||
            outBody.TryAddRange(foundation::BorrowedView<const char>(mInput.GetData() + start, length)) == false)
        {
            return false;
        }
        // Keep the bytes of the next message.
        Array<char> rest;
        if (rest.TryAddRange(foundation::BorrowedView<const char>(mInput.GetData() + start + length,
                                                                  mInput.GetSize() - start - length)) == false)
        {
            return false;
        }
        mInput = Move(rest);
        return true;
    }

private:
    [[nodiscard]] bool fill() noexcept
    {
        StaticArray<char, READ_CHUNK_BYTES> chunk{};
        while (true)
        {
#if defined(LUDUS_PLATFORM_WINDOWS)
            const isize count = ::_read(STANDARD_INPUT, chunk.GetData(), static_cast<unsigned int>(chunk.GetSize()));
#else
            const isize count = ::read(STANDARD_INPUT, chunk.GetData(), chunk.GetSize());
#endif
            if (count < 0 && errno == EINTR)
            {
                continue;
            }
            if (count <= 0)
            {
                return false;
            }
            return mInput.TryAddRange(
                       foundation::BorrowedView<const char>(chunk.GetData(), static_cast<usize>(count))) == true;
        }
    }

    Array<char> mInput;
};
} // namespace

int RunLanguageServer(const LanguageServiceOptions& options) noexcept
{
    StandardOutputSink output;
    const UniquePtr<LanguageService> service = CreateLanguageService(options, output);
    if (static_cast<bool>(service) == false)
    {
        return EXIT_FAILED;
    }
    StandardInputReader input;
    Array<char> body;
    while (service->HasExited() == false)
    {
        if (input.ReadMessage(body) == false)
        {
            // End of input without `exit`.
            return EXIT_FAILED;
        }
        service->HandleMessage(GetView(body));
    }
    return service->HasShutDown() == true ? EXIT_OK : EXIT_FAILED;
}
} // namespace ludus::tools::luslc
