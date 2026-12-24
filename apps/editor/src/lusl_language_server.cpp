#include "internal/lusl_language_server.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/tooling/shader_language/limits.hpp>
#include <ludus/tooling/shader_language/preprocessor.hpp>

#include "language_service.hpp"

#include <string_view>

#include <QList>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace language = tooling::shader_language;
namespace luslc = tools::luslc;
/// Most `--define` values; the preprocessor admits no more.
constexpr usize MAX_CONFIGURATION_VALUES = language::MAX_CONFIGURATION_VALUES;

[[nodiscard]] BorrowedView<const char> MakeView(const QByteArray& text) noexcept
{
    return BorrowedView<const char>(text.constData(), static_cast<usize>(text.size()));
}

[[nodiscard]] std::string_view MakeText(const QByteArray& text) noexcept
{
    return std::string_view(text.constData(), static_cast<usize>(text.size()));
}

class LuslLanguageServer final : public InProcessLanguageServer, private luslc::MessageSink
{
public:
    explicit LuslLanguageServer(QObject* parentOrNull) : InProcessLanguageServer(parentOrNull) {}

    /// Read `arguments` and create the service. Call once.
    [[nodiscard]] bool Start(const QStringList& arguments, QString& outError)
    {
        if (readArguments(arguments) == false)
        {
            outError = QStringLiteral("Its shader context has arguments this Editor does not know.");
            return false;
        }
        usize directoryCount = 0;
        for (const QByteArray& directory : mIncludeDirectories)
        {
            mDirectoryViews[directoryCount] = MakeView(directory);
            ++directoryCount;
        }
        usize valueCount = 0;
        for (const QByteArray& define : mDefines)
        {
            const qsizetype equals = define.indexOf('=');
            mValues[valueCount].Name = BorrowedView<const char>(define.constData(), static_cast<usize>(equals));
            mValues[valueCount].Value = BorrowedView<const char>(define.constData() + equals + 1,
                                                                 static_cast<usize>(define.size() - equals - 1));
            ++valueCount;
        }
        luslc::LanguageServiceOptions options;
        options.Root = MakeText(mRoot);
        options.TranslationUnit = MakeText(mTranslationUnit);
        options.IncludeDirectories =
            BorrowedView<const BorrowedView<const char>>(mDirectoryViews.GetData(), directoryCount);
        options.Configuration = BorrowedView<const language::ConfigurationValue>(mValues.GetData(), valueCount);
        options.Arguments = mArgumentRule;
        mService = luslc::CreateLanguageService(options, *this);
        if (static_cast<bool>(mService) == false)
        {
            outError = QStringLiteral("Its shader context directory cannot be read, or memory ran out.");
            return false;
        }
        return true;
    }

    void HandleMessage(const QByteArray& body) override
    {
        mService->HandleMessage(MakeText(body));
    }

private:
    void Write(std::string_view body) noexcept override
    {
        Q_EMIT MessageWritten(QByteArray(body.data(), static_cast<qsizetype>(body.size())));
    }

    [[nodiscard]] bool readArguments(const QStringList& arguments)
    {
        if (arguments.isEmpty() == true || arguments.first() != QStringLiteral("lsp"))
        {
            return false;
        }
        for (qsizetype index = 1; index < arguments.size(); index += 2)
        {
            if (index + 1 == arguments.size())
            {
                return false;
            }
            const QString& name = arguments.at(index);
            const QByteArray value = arguments.at(index + 1).toUtf8();
            if (name == QStringLiteral("--root"))
            {
                mRoot = value;
            }
            else if (name == QStringLiteral("--translation-unit"))
            {
                mTranslationUnit = value;
            }
            else if (name == QStringLiteral("--include-directory") &&
                     static_cast<usize>(mIncludeDirectories.size()) < language::MAX_INCLUDE_DIRECTORIES)
            {
                mIncludeDirectories.append(value);
            }
            else if (name == QStringLiteral("--argument-bindings") &&
                     (value == QByteArrayLiteral("directional") || value == QByteArrayLiteral("compatible")))
            {
                mArgumentRule = value == QByteArrayLiteral("directional") ? language::ArgumentRule::Directional
                                                                          : language::ArgumentRule::Compatible;
            }
            else if (name == QStringLiteral("--define") && value.contains('=') == true &&
                     static_cast<usize>(mDefines.size()) < MAX_CONFIGURATION_VALUES)
            {
                mDefines.append(value);
            }
            else
            {
                return false;
            }
        }
        return mRoot.isEmpty() == false;
    }

    // The service borrows these for its lifetime.
    QByteArray mRoot;
    QByteArray mTranslationUnit;
    QList<QByteArray> mIncludeDirectories;
    QList<QByteArray> mDefines;
    StaticArray<BorrowedView<const char>, language::MAX_INCLUDE_DIRECTORIES> mDirectoryViews{};
    StaticArray<language::ConfigurationValue, MAX_CONFIGURATION_VALUES> mValues{};
    language::ArgumentRule mArgumentRule = language::ArgumentRule::Directional;
    core::UniquePtr<luslc::LanguageService> mService;
};
} // namespace

InProcessLanguageServer*
CreateLuslLanguageServer(const QStringList& arguments, QObject* parentOrNull, QString& outError)
{
    LuslLanguageServer* server = new LuslLanguageServer(parentOrNull);
    if (server->Start(arguments, outError) == false)
    {
        delete server;
        return nullptr;
    }
    return server;
}
} // namespace ludus::editor
