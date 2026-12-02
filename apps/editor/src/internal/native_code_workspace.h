#pragma once

#include "internal/code_navigation_results.h"

#include <QFileSystemWatcher>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>

namespace ludus::editor
{
class CodeDocumentTab;
class CodeEditorArea;
class NativeCodeSession;

/// Owns the selected native build context and the clangd adapters for open Code tabs.
class NativeCodeWorkspace final : public QObject, public CodeNavigationViewHost, public CodeNavigationSourceResolver
{
public:
    explicit NativeCodeWorkspace(CodeEditorArea& inoutArea);
    void SetProject(const QString& root, const QString& descriptor, const QString& preset);
    void Attach(CodeDocumentTab& inoutTab);
    void Detach(CodeDocumentTab& inoutTab);
    void RefreshSetup();
    void SourceSaved(CodeDocumentTab& inoutTab);
    void ActivateAnalysis(NativeCodeSession& inoutSession);

    [[nodiscard]] const QString& GetRoot() const noexcept;
    [[nodiscard]] const QString& GetBuildDirectory() const noexcept;
    [[nodiscard]] const QString& GetSetupProblem() const noexcept;
    [[nodiscard]] bool CanEditSource(const QString& path) const;
    [[nodiscard]] QString GetReadOnlyExplanation(const QString& path) const;

    [[nodiscard]] CodeNavigationSource ResolveSource(const QString& uri, bool isEdit) const override;
    [[nodiscard]] CodeNavigation* OpenNavigationTarget(const CodeNavigationTarget& target) override;
    [[nodiscard]] CodeNavigation* ActivateNavigationView(CodeNavigation* viewOrNull, const QString& file) override;

private:
    void invalidateAnalysis();

    CodeEditorArea& mArea;
    QFileSystemWatcher mWatch;
    QHash<CodeDocumentTab*, NativeCodeSession*> mSessions;
    QPointer<CodeNavigation> mHistoryOwner;
    NativeCodeSession* mActiveSessionOrNull = nullptr;
    QString mRoot;
    QString mDescriptor;
    QString mPreset;
    QString mBuild;
    QString mSdkHeaders;
    QString mSetupProblem;
    QString mSetupIdentity;
};
} // namespace ludus::editor
