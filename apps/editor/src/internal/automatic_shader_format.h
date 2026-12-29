#pragma once

#include "internal/code_language_registry.h"

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QTimer>

class QMenu;
class QFutureWatcherBase;
namespace ludus::editor
{
struct ShaderFormatContext;
class CodeDocumentController;
class CodeEditor;
class CodeDocumentTab;
class ShaderFormatHost;

/// One running and one coalesced typed trigger per view. No widget crosses the worker boundary.
class ShaderTyping final : public QObject
{
public:
    ShaderTyping(CodeEditor& inoutEditor,
                 CodeDocumentController& inoutDocument,
                 const ShaderFormatHost& host,
                 const CodeDocumentTab* tabOrNull,
                 QObject* parent);
    ~ShaderTyping() override;
    void Cancel();

private:
#if !defined(Q_OS_WASM)
    void start();
    CodeEditor& mEditor;
    CodeDocumentController& mDocument;
    const ShaderFormatHost& mHost;
    const CodeDocumentTab* mTabOrNull;
    QTimer mDebounce;
    QFutureWatcherBase* mWatcherOrNull = nullptr;
    foundation::int32 mPosition = 0;
    QChar mCharacter;
    bool mCanPublish = false;
    bool mHasPending = false;
#endif
};

/// One deadline shared by every dirty shader in a synchronous host save.
inline constexpr foundation::int32 SHADER_SAVE_MILLISECONDS = 750;

/// The draft to publish through the host, or an empty replacement when nothing changed.
struct ShaderSaveLayout final
{
    QByteArray Replacement;
    QString Warning;
};

/// Snapshot the language preference and lay out a changed file. The worker has no access to the host.
/// A failure leaves Replacement null and gives the host a warning to show after a successful write.
[[nodiscard]] ShaderSaveLayout PrepareShaderSave(CodeLanguage language,
                                                 const ShaderFormatContext& context,
                                                 const QByteArray& draft,
                                                 const QByteArray& saved,
                                                 foundation::int32 timeoutMilliseconds = SHADER_SAVE_MILLISECONDS);

/// Personal language settings, shared by graph and project file views.
void PopulateShaderFormattingMenu(QMenu& inoutMenu, CodeLanguage language);
} // namespace ludus::editor
