#pragma once

#include "internal/code_assistance.h"
#include "internal/code_formatter.h"

#include <QFileSystemWatcher>
#include <QPointer>
#include <QTemporaryDir>

QT_BEGIN_NAMESPACE
class QDialog;
QT_END_NAMESPACE

#if !defined(Q_OS_WASM)
#    include <QProcess>
#endif

namespace ludus::editor
{
/// Native language assistance for one bound Scripts editor. Temporary definitions
/// are derived from the selected contract without cooking or changing a project.
class ScriptLanguageService final : public QObject
{
public:
    ScriptLanguageService(CodeEditor& inoutEditor,
                          CodeDocumentController& inoutDocument,
                          const QString& python,
                          const QString& toolingRoot);
    ~ScriptLanguageService() override;

    void SetSource(const QString& package, const QString& contract, const QString& file);
    void SetTargetProfile(const QString& profile);
    void ShowTools(QWidget& inoutParent);
    void ShowBindingExample(QWidget& inoutParent, const QString& sdk);
    void InvalidateContract();

private:
    void prepare();
    void publishContext();
    void fail(const QString& message);
    void report(const QString& message);
    void stopPreparation();
    [[nodiscard]] QString findTool(const QString& name, const QString& version) const;

    CodeEditor& mEditor;
    QString mPython;
    QString mToolingRoot;
    CodeAssistance mAssistance;
    CodeFormatter mFormatter;
    QTemporaryDir mTemporary;
    QFileSystemWatcher mInputs;
    QPointer<QDialog> mGuideOrNull;
    QTimer mDeadline;
    QString mPackage;
    QString mContract;
    QString mFile;
    QString mProfile;
    QString mServer;
    QString mExample;
    QString mDefinitionsPath;
    QByteArray mContractHash;
    QByteArray mOutput;
    foundation::uint64 mGeneration = 0;
#if !defined(Q_OS_WASM)
    enum class Preparation : foundation::uint8
    {
        Idle,
        Version,
        Definitions,
    };
    QProcess mProcess;
    Preparation mPreparation = Preparation::Idle;
#endif
};
} // namespace ludus::editor
