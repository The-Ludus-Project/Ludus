#include "internal/code_document_tab.h"
#include "internal/code_editor_area.h"
#include "internal/code_navigation.h"
#include "internal/code_workspace_edit_preview.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QProcess>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;

constexpr int32 WAIT_MILLISECONDS = 15000;
constexpr int32 BUILD_MILLISECONDS = 45000;
const QString PRESET = QStringLiteral("native-test");
const QString BUILD = QStringLiteral("out/build/") + PRESET;

QString WriteFixture(const QDir& directory, const QString& name, const QByteArray& bytes)
{
    const QString path = directory.absoluteFilePath(name);
    REQUIRE(directory.mkpath(QFileInfo(path).absolutePath()) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
    file.close();
    return QFileInfo(path).canonicalFilePath();
}

QByteArray ReadFixture(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

CodeDocumentTab& GetActiveTab(CodeEditorArea& inoutArea)
{
    CodeDocumentTab* tabOrNull = inoutArea.GetActiveTabOrNull();
    REQUIRE(tabOrNull != nullptr);
    return *tabOrNull;
}

QLabel& GetStatus(CodeDocumentTab& inoutTab)
{
    QLabel* labelOrNull = inoutTab.findChild<QLabel*>(QStringLiteral("nativeCodeMessage"));
    REQUIRE(labelOrNull != nullptr);
    return *labelOrNull;
}

void PlaceCaret(CodeEditor& inoutEditor, const QString& word)
{
    const qsizetype position = inoutEditor.toPlainText().indexOf(word);
    REQUIRE(position >= 0);
    QTextCursor cursor(inoutEditor.document());
    cursor.setPosition(static_cast<int32>(position + 1));
    inoutEditor.setTextCursor(cursor);
    inoutEditor.setFocus();
}

int32 RunFixture(const QString& program, const QStringList& arguments)
{
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(program, arguments);
    REQUIRE(process.waitForFinished(BUILD_MILLISECONDS) == true);
    const QByteArray output = process.readAll();
    INFO(output.constData());
    REQUIRE(process.exitStatus() == QProcess::NormalExit);
    if (process.exitCode() != 0 && output.isEmpty() == false)
    {
        WARN(output.constData());
    }
    return process.exitCode();
}

void RequestRename(CodeEditor& inoutEditor, const QString& oldName, const QString& newName)
{
    PlaceCaret(inoutEditor, oldName);
    QAction* actionOrNull = inoutEditor.findChild<QAction*>(QStringLiteral("codeEditorRename"));
    REQUIRE(actionOrNull != nullptr);
    REQUIRE(actionOrNull->isEnabled() == true);
    actionOrNull->trigger();
    QLineEdit* boxOrNull = inoutEditor.findChild<QLineEdit*>(QStringLiteral("codeEditorRenameBox"));
    REQUIRE(boxOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([boxOrNull]() { return boxOrNull->isVisible() == true; }, WAIT_MILLISECONDS) == true);
    boxOrNull->setText(newName);
    QTest::keyClick(boxOrNull, Qt::Key_Return, Qt::ShiftModifier);
}
} // namespace

TEST_CASE("Native Code tabs diagnose missing or stale active compilation databases", "[code-editor][clangd]")
{
    const QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir root(QFileInfo(temporary.path()).canonicalFilePath());
    const QString source = WriteFixture(root, QStringLiteral("source.cpp"), QByteArrayLiteral("int main() {}\n"));
    const QString project = WriteFixture(root, QStringLiteral("ludus.project.json"), QByteArrayLiteral("{}"));
    const QString settings = WriteFixture(root, QStringLiteral("CMakeLists.txt"), QByteArrayLiteral("project(Test)\n"));
    CodeEditorArea area;
    area.SetProject(root.path(), 1);
    area.SetNativeProject(root.path(), project, PRESET);
    area.show();
    REQUIRE(area.OpenFile(source, false) == true);
    CodeDocumentTab& tab = GetActiveTab(area);
    QLabel& status = GetStatus(tab);
    REQUIRE(status.text().contains(QStringLiteral("no compilation database")) == true);
    QPushButton* configureOrNull = tab.findChild<QPushButton*>(QStringLiteral("nativeCodeConfigure"));
    REQUIRE(configureOrNull != nullptr);
    REQUIRE(configureOrNull->isVisible() == true);
    QSignalSpy configure(&area, &CodeEditorArea::ConfigureNativeCodeRequested);
    QTest::mouseClick(configureOrNull, Qt::LeftButton);
    CHECK(configure.count() == 1);
    CHECK(QFileInfo::exists(root.filePath(BUILD)) == false);

    static_cast<void>(WriteFixture(root,
                                   BUILD + QStringLiteral("/CMakeCache.txt"),
                                   QByteArrayLiteral("CMAKE_HOME_DIRECTORY:INTERNAL=") +
                                       QFileInfo(root.path()).canonicalFilePath().toUtf8() + '\n'));
    const QString database = WriteFixture(root,
                                          BUILD + QStringLiteral("/compile_commands.json"),
                                          QByteArrayLiteral("[{ \"file\": \"source.cpp\" }]\n"));
    area.CheckExternalChanges();
    const bool didClear = status.text().isEmpty();
    INFO(status.text().toStdString());
    REQUIRE(didClear == true);
    QFile buildInput(settings);
    REQUIRE(buildInput.open(QIODevice::ReadWrite) == true);
    constexpr int32 STALE_SECONDS = 2;
    REQUIRE(buildInput.setFileTime(QFileInfo(database).lastModified().addSecs(STALE_SECONDS),
                                   QFileDevice::FileModificationTime) == true);
    buildInput.close();
    area.CheckExternalChanges();
    REQUIRE(status.text().contains(QStringLiteral("changed since")) == true);
    area.SetNativeProject(root.path(), project, QStringLiteral("another-preset"));
    CHECK(status.text().contains(QStringLiteral("no compilation database")) == true);
    CHECK(tab.IsDirty() == false);
    CHECK(ReadFixture(source) == QByteArrayLiteral("int main() {}\n"));
}

TEST_CASE("Pinned clangd navigates and qualifies C++ rename against an installed Ludus SDK",
          "[code-editor][clangd][installed-sdk]")
{
    const QString sdk = qEnvironmentVariable("LUDUS_CLANGD_TEST_SDK");
    if (sdk.isEmpty() == true)
    {
        SKIP("Set LUDUS_CLANGD_TEST_SDK to an installed native Ludus SDK to run the qualification.");
    }
    const QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir root(QFileInfo(temporary.path()).canonicalFilePath());
    const QString project = WriteFixture(root, QStringLiteral("ludus.project.json"), QByteArrayLiteral("{}"));
    static_cast<void>(WriteFixture(root,
                                   QStringLiteral("CMakeLists.txt"),
                                   QByteArrayLiteral("cmake_minimum_required(VERSION 3.28)\n"
                                                     "project(LudusClangdAcceptance LANGUAGES CXX)\n"
                                                     "set(CMAKE_CXX_SCAN_FOR_MODULES OFF)\n"
                                                     "set(CMAKE_CXX_EXTENSIONS OFF)\n"
                                                     "find_package(Ludus CONFIG REQUIRED)\n"
                                                     "add_executable(binding main.cpp project_value.cpp scoped.cpp)\n"
                                                     "target_link_libraries(binding PRIVATE Ludus::FoundationBase)\n"
                                                     "target_compile_features(binding PRIVATE cxx_std_23)\n")));
    static_cast<void>(
        WriteFixture(root, QStringLiteral(".clang-format"), QByteArrayLiteral("BasedOnStyle: LLVM\nIndentWidth: 4\n")));
    const QByteArray declaration = QByteArrayLiteral("int GetProjectValue();\nint GetScopedValue();\n");
    const QString header = WriteFixture(root, QStringLiteral("project_value.hpp"), declaration);
    const QByteArray definition =
        QByteArrayLiteral("#include \"project_value.hpp\"\n#include <ludus/foundation/base/compiler.h>\n"
                          "LUDUS_NOINLINE int GetProjectValue() { return 17; }\n");
    const QString implementation = WriteFixture(root, QStringLiteral("project_value.cpp"), definition);
    const QByteArray direct =
        QByteArrayLiteral("#include \"project_value.hpp\"\n"
                          "int main(){return GetProjectValue() == 17 && GetScopedValue() == 1719 ? 0 : 1;}\n");
    const QString main = WriteFixture(root, QStringLiteral("main.cpp"), direct);
    const QByteArray scoped = QByteArrayLiteral("#include \"project_value.hpp\"\nint GetScopedValue() {\n"
                                                "    const auto GetLocalValue = []() { return 19; };\n"
                                                "    return GetProjectValue() * 100 + GetLocalValue();\n}\n");
    const QString caller = WriteFixture(root, QStringLiteral("scoped.cpp"), scoped);

    const QString cmake = QString::fromUtf8(LUDUS_TEST_CMAKE);
    const QString build = root.filePath(BUILD);
    REQUIRE(RunFixture(cmake,
                       {QStringLiteral("-S"),
                        root.path(),
                        QStringLiteral("-B"),
                        build,
                        QStringLiteral("-G"),
                        QStringLiteral("Ninja"),
                        QStringLiteral("-DCMAKE_MAKE_PROGRAM=") + QString::fromUtf8(LUDUS_TEST_NINJA),
                        QStringLiteral("-DCMAKE_CXX_COMPILER=") + QString::fromUtf8(LUDUS_TEST_CXX),
                        QStringLiteral("-DCMAKE_OSX_SYSROOT=") + QString::fromUtf8(LUDUS_TEST_SYSROOT),
                        QStringLiteral("-DCMAKE_PREFIX_PATH=") + sdk,
                        QStringLiteral("-DCMAKE_BUILD_TYPE=RelWithDebInfo"),
                        QStringLiteral("-DCMAKE_EXPORT_COMPILE_COMMANDS=ON")}) == 0);
    const auto buildAndRun = [&]() {
        REQUIRE(RunFixture(cmake, {QStringLiteral("--build"), build}) == 0);
        return RunFixture(QDir(build).filePath(QStringLiteral("binding")
#if defined(Q_OS_WIN)
                                                   ".exe"
#endif
                                               ),
                          {});
    };
    REQUIRE(buildAndRun() == 0);

    CodeEditorArea area;
    area.resize(900, 640);
    area.SetProject(root.path(), 1);
    area.SetNativeProject(root.path(), project, PRESET);
    area.show();
    REQUIRE(area.OpenFile(main, false) == true);
    CodeDocumentTab& mainTab = GetActiveTab(area);
    QLabel& status = GetStatus(mainTab);
    INFO(status.text().toStdString());
    REQUIRE(status.text().isEmpty() == true);

    CodeEditor& mainEditor = mainTab.GetEditor();
    QCoreApplication::processEvents();
    PlaceCaret(mainEditor, QStringLiteral("GetProjectValue"));
    REQUIRE(mainEditor.GetNavigation().RequestDefinition() == true);
    const bool didNavigateToProject = QTest::qWaitFor(
        [&]() {
            const QString& path = GetActiveTab(area).GetPath();
            return path == implementation || path == header;
        },
        WAIT_MILLISECONDS);
    INFO(status.text().toStdString());
    INFO(mainEditor.GetLanguageServerStatus().toStdString());
    INFO(mainEditor.GetLanguageServerDetail().toStdString());
    REQUIRE(didNavigateToProject == true);
    REQUIRE(GetActiveTab(area).GetEditor().textCursor().selectedText() == QStringLiteral("GetProjectValue"));
    REQUIRE(area.OpenFile(implementation, false) == true);
    CodeDocumentTab& implementationTab = GetActiveTab(area);
    CodeEditor& implementationEditor = implementationTab.GetEditor();
    QCoreApplication::processEvents();
    PlaceCaret(implementationEditor, QStringLiteral("LUDUS_NOINLINE"));
    REQUIRE(implementationEditor.GetNavigation().RequestDefinition() == true);
    const QString sdkHeader =
        QFileInfo(QDir(sdk).filePath(QStringLiteral("include/ludus/foundation/base/compiler.h"))).canonicalFilePath();
    const bool didNavigateToSdk = QTest::qWaitFor(
        [&]() {
            const CodeDocumentTab* tabOrNull = area.GetActiveTabOrNull();
            return tabOrNull != nullptr && tabOrNull->GetPath() == sdkHeader;
        },
        WAIT_MILLISECONDS);
    INFO(GetStatus(implementationTab).text().toStdString());
    INFO(implementationEditor.GetLanguageServerStatus().toStdString());
    INFO(implementationEditor.GetLanguageServerDetail().toStdString());
    REQUIRE(didNavigateToSdk == true);
    CodeDocumentTab& sdkTab = GetActiveTab(area);
    CHECK(sdkTab.IsReadOnly() == true);
    CHECK(area.CanSaveActiveTab() == false);
    sdkTab.GetEditor().GetNavigation().Back();
    CHECK(GetActiveTab(area).GetPath() == implementation);

    REQUIRE(area.ActivateTab(mainTab) == true);
    QAction* formatterOrNull = mainEditor.findChild<QAction*>(QStringLiteral("codeEditorFormat"));
    REQUIRE(formatterOrNull != nullptr);
    REQUIRE(formatterOrNull->isEnabled() == true);
    formatterOrNull->trigger();
    REQUIRE(QTest::qWaitFor([&mainTab]() { return mainTab.IsDirty() == true; }, WAIT_MILLISECONDS) == true);
    CHECK(mainEditor.toPlainText().contains(QStringLiteral("int main() {")) == true);
    CHECK(ReadFixture(main) == direct);
    REQUIRE(area.SaveActiveTab() == true);
    const QByteArray formatted = ReadFixture(main);

    REQUIRE(area.OpenFile(implementation, false) == true);
    CodeDocumentTab& origin = GetActiveTab(area);
    QLabel& renameStatus = GetStatus(origin);
    CHECK(ReadFixture(header) == declaration);
    RequestRename(origin.GetEditor(), QStringLiteral("GetProjectValue"), QStringLiteral("GetFreshValue"));
    const auto findPreview = [&origin]() { return origin.findChild<CodeWorkspaceEditPreview*>(); };
    const bool didReceivePreview =
        QTest::qWaitFor([&]() { return findPreview() != nullptr && findPreview()->isVisible() == true; },
                        WAIT_MILLISECONDS);
    INFO(renameStatus.text().toStdString());
    INFO(origin.GetEditor().GetLanguageServerStatus().toStdString());
    INFO(origin.GetEditor().GetLanguageServerDetail().toStdString());
    REQUIRE(didReceivePreview == true);
    CHECK(findPreview()->GetEditCount() == 4);
    findPreview()->accept();
    CHECK(ReadFixture(header) == declaration);
    CHECK(ReadFixture(implementation) == definition);
    CHECK(ReadFixture(main) == formatted);
    CHECK(ReadFixture(caller) == scoped);
    origin.GetEditor().Undo();
    CHECK(area.HasDirtyBuffers() == false);
    origin.GetEditor().Redo();
    CHECK(area.HasDirtyBuffers() == true);
    area.SaveAllCodeBuffers();
    REQUIRE(area.HasDirtyBuffers() == false);
    const QByteArray renamedHeader = ReadFixture(header);
    const QByteArray renamedDefinition = ReadFixture(implementation);
    const QByteArray renamedMain = ReadFixture(main);
    const QByteArray renamedCaller = ReadFixture(caller);
    CHECK(renamedHeader.contains("GetFreshValue()") == true);
    CHECK(renamedDefinition.contains("GetFreshValue()") == true);
    CHECK(renamedMain.contains("GetFreshValue()") == true);
    CHECK(renamedCaller.contains("GetFreshValue() * 100 + GetLocalValue()") == true);
    CHECK(renamedCaller.contains("const auto GetLocalValue") == true);
    REQUIRE(buildAndRun() == 0);

    RequestRename(origin.GetEditor(), QStringLiteral("GetFreshValue"), QStringLiteral("GetLocalValue"));
    REQUIRE(QTest::qWaitFor(
                [&]() {
                    return (findPreview() != nullptr && findPreview()->isVisible() == true) ||
                           renameStatus.text().contains(QStringLiteral("conflict"), Qt::CaseInsensitive) == true ||
                           renameStatus.text().contains(QStringLiteral("rename"), Qt::CaseInsensitive) == true;
                },
                WAIT_MILLISECONDS) == true);
    if (findPreview() != nullptr && findPreview()->isVisible() == true)
    {
        const QLabel* warningOrNull = findPreview()->findChild<QLabel*>(QStringLiteral("codeWorkspaceEditWarning"));
        REQUIRE(warningOrNull != nullptr);
        CHECK(warningOrNull->text().contains(QStringLiteral("can bind")) == true);
        findPreview()->accept();
        area.SaveAllCodeBuffers();
        REQUIRE(area.OpenFile(caller, false) == true);
        CodeEditor& callerEditor = GetActiveTab(area).GetEditor();
        PlaceCaret(callerEditor, QStringLiteral("GetLocalValue() *"));
        REQUIRE(callerEditor.GetNavigation().RequestDefinition() == true);
        constexpr int32 LOCAL_CALLABLE_LINE = 2;
        const bool didResolve = QTest::qWaitFor(
            [&]() {
                const QString& path = GetActiveTab(area).GetPath();
                return path == implementation || path == header ||
                       (callerEditor.textCursor().blockNumber() == LOCAL_CALLABLE_LINE &&
                        callerEditor.textCursor().selectedText() == QStringLiteral("GetLocalValue"));
            },
            WAIT_MILLISECONDS);
        REQUIRE(didResolve == true);
        const QString& destination = GetActiveTab(area).GetPath();
        const bool didNavigateToDefinition = destination == implementation || destination == header;
        const int32 result = buildAndRun();
        if (didNavigateToDefinition == false || result != 0)
        {
            WARN("clangd qualification failure: the colliding rename did not preserve C++ name binding");
        }
        // The independent runtime oracle changes iff the local callable captured this reference.
        CHECK(didNavigateToDefinition == (result == 0));
    }
    else
    {
        INFO(renameStatus.text().toStdString());
        CHECK(renameStatus.isVisible() == true);
        CHECK(area.HasDirtyBuffers() == false);
        CHECK(ReadFixture(header) == renamedHeader);
        CHECK(ReadFixture(implementation) == renamedDefinition);
        CHECK(ReadFixture(main) == renamedMain);
        CHECK(ReadFixture(caller) == renamedCaller);
    }
}
