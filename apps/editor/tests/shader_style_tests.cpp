#include "internal/code_formatter.h"
#include "internal/code_keymap.h"
#include "internal/editor_commands.h"
#include "internal/shader_style_inspector.h"
#include "internal/shader_style_preview.h"

#include <ludus/foundation/base/core.h>

#include <catch2/catch_test_macros.hpp>

#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QInputMethodEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>
#include <QVariant>

using namespace ludus::editor;
using namespace ludus::foundation;

namespace
{
void WriteStyle(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

struct StyleProject final
{
    QTemporaryDir Root;
    ShaderStyleInput Input;
    QString Parent;
    QString Local;

    StyleProject()
    {
        REQUIRE(Root.isValid() == true);
        REQUIRE(QDir(Root.path()).mkdir(QStringLiteral("Shaders")) == true);
        Input.Paths.ProjectRoot = QDir(Root.path()).canonicalPath();
        Input.Paths.SourcePath = Input.Paths.ProjectRoot + QStringLiteral("/Shaders/Surface.lusl");
        Parent = Input.Paths.ProjectRoot + QStringLiteral("/.lusl-format");
        Local = Input.Paths.ProjectRoot + QStringLiteral("/Shaders/.lusl-format");
        WriteStyle(Parent, QByteArrayLiteral("# parent\nIndentWidth: 2\n"));
        Input.Draft = QByteArrayLiteral("BasedOnStyle: InheritParentConfig\n");
        Input.Source = QByteArrayLiteral("void Main(){\nint x=1;\nint y=2;\n}\n");
    }
};

template <typename Widget>
Widget* Find(QDialog& inoutDialog, const QString& name)
{
    Widget* widgetOrNull = inoutDialog.findChild<Widget*>(name);
    REQUIRE(widgetOrNull != nullptr);
    return widgetOrNull;
}
} // namespace

TEST_CASE("Shader style drafts preserve inherited values, flow siblings and comments", "[editor][shader-style]")
{
    StyleProject project;
    ShaderStyleInput& input = project.Input;
    input.Draft += "# local\nLudus:\n  Wrapping: {MaxAlignmentColumn: 40, PreferFewerLines: true}\n";
    const QString width = QStringLiteral("IndentWidth");
    const QString column = QStringLiteral("Ludus.Wrapping.MaxAlignmentColumn");
    ShaderStylePreview result = PreviewShaderStyle(input);
    INFO(result.Error.toStdString());
    REQUIRE(result.Error.isEmpty() == true);
    CHECK(result.Options.value(width).Origin == QStringLiteral(".lusl-format:2"));
    CHECK(result.Options.value(width).Value == QStringLiteral("2"));
    CHECK(result.After.contains(QStringLiteral("\n  int")) == true);
    input.Draft = EditShaderStyle(input.Draft, result, width, QStringLiteral("6"));
    result = PreviewShaderStyle(input);
    REQUIRE(result.Error.isEmpty() == true);
    CHECK(result.Options.value(width).History.size() == 3);
    CHECK(result.After.contains(QStringLiteral("\n      int")) == true);
    CHECK(result.Difference.contains(QStringLiteral("+ ")) == true);
    input.Draft = EditShaderStyle(input.Draft, result, width, {});
    result = PreviewShaderStyle(input);
    CHECK(result.Options.value(width).Value == QStringLiteral("2"));
    input.Draft = EditShaderStyle(input.Draft, result, column, {});
    result = PreviewShaderStyle(input);
    REQUIRE(result.IsResolved == true);
    CHECK(input.Draft.contains("# local\n") == true);
    CHECK(input.Draft.contains("PreferFewerLines: true") == true);
    CHECK(result.Options.value(column).Value == QStringLiteral("80"));
    input.Draft = EditShaderStyle(input.Draft, result, column, QStringLiteral("30"));
    result = PreviewShaderStyle(input);
    CHECK(result.Options.value(column).Value == QStringLiteral("30"));
    const QByteArray nested = QByteArrayLiteral("Ludus:\n  Wrapping: {MaxAlignmentColumn: 30}\n");
    ShaderStyleInput single = input;
    single.Draft = nested;
    const ShaderStylePreview only = PreviewShaderStyle(single);
    REQUIRE(only.IsResolved == true);
    single.Draft = EditShaderStyle(nested, only, column, {});
    CHECK(single.Draft.trimmed() == QByteArrayLiteral("BasedOnStyle: Ludus"));
    CHECK(PreviewShaderStyle(single).IsResolved == true);
    input.Draft = result.Expanded;
    const ShaderStylePreview expanded = PreviewShaderStyle(input);
    INFO(expanded.Error.toStdString());
    REQUIRE(expanded.Error.isEmpty() == true);
    CHECK(expanded.Expanded == input.Draft);
    CHECK(expanded.After == result.After);
    CHECK(QFile::exists(project.Local) == false);
}

TEST_CASE("Apply rejects an inherited edit, a newly created layer and a newer local file", "[editor][shader-style]")
{
    StyleProject project;
    ShaderStyleInput& input = project.Input;
    input.Draft += "ColumnLimit: 90\n";
    const ShaderStyleFile initial = ReadShaderStyleFile(input.Paths);
    REQUIRE(initial.IsWritable == true);
    ShaderStylePreview preview = PreviewShaderStyle(input);
    REQUIRE(preview.IsResolved == true);
    WriteStyle(project.Parent, QByteArrayLiteral("IndentWidth: 3\n"));
    CHECK(ApplyShaderStyle(input, initial, preview).isEmpty() == false);
    CHECK(QFile::exists(project.Local) == false);
    preview = PreviewShaderStyle(input);
    WriteStyle(project.Local, QByteArrayLiteral("IndentWidth: 5\n"));
    CHECK(ApplyShaderStyle(input, initial, preview).isEmpty() == false);
    const ShaderStyleFile local = ReadShaderStyleFile(input.Paths);
    WriteStyle(project.Local, QByteArrayLiteral("IndentWidth: 7\n"));
    CHECK(ApplyShaderStyle(input, local, preview).isEmpty() == false);
    const ShaderStyleFile latest = ReadShaderStyleFile(input.Paths);
    CHECK(latest.Bytes == QByteArrayLiteral("IndentWidth: 7\n"));
    REQUIRE(ApplyShaderStyle(input, latest, preview).isEmpty() == true);
    CHECK(ReadShaderStyleFile(input.Paths).Bytes == input.Draft);
    CHECK(QFile::exists(input.Paths.SourcePath) == false);
}

TEST_CASE("Selection previews retain the rest of the draft in both shader languages", "[editor][shader-style]")
{
    StyleProject project;
    ShaderStyleInput& input = project.Input;
    input.Paths.IsSelection = true;
    input.Selections.append({ .Offset = 13, .Size = 8 });
    const ShaderStylePreview result = PreviewShaderStyle(input);
    INFO(result.Error.toStdString());
    REQUIRE(result.Error.isEmpty() == true);
    CHECK(result.After.contains(QStringLiteral("int x = 1;")) == true);
    CHECK(result.After.contains(QStringLiteral("int y=2;")) == true);
#if !defined(Q_OS_WASM)
    input.IsSlang = true;
    input.Paths.SourcePath += QStringLiteral(".slang");
    input.Paths.ToolingRoot = QStringLiteral(LUDUS_TEST_TOOLING_ROOT);
    input.Paths.PythonPath = QStringLiteral(LUDUS_TEST_PYTHON);
    input.Paths.ClangFormat = FindShaderFormatter();
    if (input.Paths.ClangFormat.isEmpty() == true)
    {
        SKIP("Install clang-format 23 to preview Slang.");
    }
    const ShaderStylePreview slang = PreviewShaderStyle(input);
    INFO(slang.Error.toStdString());
    REQUIRE(slang.Error.isEmpty() == true);
    CHECK(slang.After.contains(QStringLiteral("int x = 1;")) == true);
    CHECK(slang.After.contains(QStringLiteral("int y=2;")) == true);
#endif
}

TEST_CASE("Inspect, compose, supersede a preview, recover and cancel without saving", "[editor][shader-style]")
{
    StyleProject project;
    QWidget host;
    QDialog* dialog = CreateShaderStyleInspector(project.Input, host);
    dialog->show();
    QPushButton* apply = Find<QPushButton>(*dialog, QStringLiteral("applyStyle"));
    QPlainTextEdit* draft = Find<QPlainTextEdit>(*dialog, QStringLiteral("styleDraft"));
    QPlainTextEdit* after = Find<QPlainTextEdit>(*dialog, QStringLiteral("styleAfter"));
    QComboBox* source = Find<QComboBox>(*dialog, QStringLiteral("previewSource"));
    QLabel* status = Find<QLabel>(*dialog, QStringLiteral("styleStatus"));
    QLineEdit* filter = Find<QLineEdit>(*dialog, QStringLiteral("searchStyle"));
    QTreeWidget* table = Find<QTreeWidget>(*dialog, QStringLiteral("styleProperties"));
    REQUIRE(QTest::qWaitFor([apply]() { return apply->isEnabled(); }) == true);
    for (const CodeKeymapProfile profile : {CodeKeymapProfile::Ludus, CodeKeymapProfile::VsCode})
    {
        QString shortcut;
        for (const CodeKeymapBinding& binding : CodeKeymap::GetProfileBindings(profile))
        {
            if (binding.CommandId == QString::fromLatin1(SHADER_STYLE_COMMAND_ID))
            {
                shortcut = binding.Shortcut;
            }
        }
        CHECK(shortcut == QStringLiteral("Ctrl+Alt+I"));
    }
    filter->setFocus();
    QInputMethodEvent composing(QStringLiteral("あ"), {});
    QApplication::sendEvent(filter, &composing);
    CHECK(filter->text().isEmpty() == true);
    QInputMethodEvent commit;
    commit.setCommitString(QStringLiteral("ColumnLimit"));
    QApplication::sendEvent(filter, &commit);
    REQUIRE(table->currentItem() != nullptr);
    CHECK(table->currentItem()->text(0) == QStringLiteral("ColumnLimit"));
    QTest::keyClick(filter, Qt::Key_Tab);
    CHECK(dialog->focusWidget() == table);
    source->setCurrentIndex(2);
    draft->setPlainText(QStringLiteral("IndentWidth: 8"));
    QApplication::processEvents();
    draft->setPlainText(QStringLiteral("IndentWidth: 3"));
    REQUIRE(QTest::qWaitFor([apply]() { return apply->isEnabled(); }) == true);
    const QString valid = after->toPlainText();
    CHECK(valid.contains(QStringLiteral("\n   int")) == true);
    draft->setPlainText(QStringLiteral("IndentWidth: 0"));
    REQUIRE(QTest::qWaitFor([status]() { return status->text().contains(QStringLiteral("last valid")); }) == true);
    CHECK(after->toPlainText() == valid);
    CHECK(apply->isEnabled() == false);
    draft->setPlainText(QStringLiteral("IndentWidth: 4"));
    REQUIRE(QTest::qWaitFor([apply]() { return apply->isEnabled(); }) == true);
    WriteStyle(project.Local, QByteArrayLiteral("IndentWidth: 6\n"));
    apply->click();
    CHECK(status->text().contains(QStringLiteral("changed on disk")) == true);
    Find<QPushButton>(*dialog, QStringLiteral("reloadStyle"))->click();
    REQUIRE(QTest::qWaitFor([apply]() { return apply->isEnabled(); }) == true);
    CHECK(draft->toPlainText() == QStringLiteral("IndentWidth: 6\n"));
    draft->setPlainText(QStringLiteral("IndentWidth: 7"));
    QTest::keyClick(dialog, Qt::Key_Escape);
    CHECK(dialog->isVisible() == false);
    CHECK(ReadShaderStyleFile(project.Input.Paths).Bytes == QByteArrayLiteral("IndentWidth: 6\n"));
}

TEST_CASE("Project overrides and personal triggers commit separately from a shader", "[editor][shader-style]")
{
    StyleProject project;
    QWidget host;
    const QString settingsKey = QStringLiteral("codeEditor/lusl/saveScope");
    QSettings settings;
    const QVariant saved = settings.value(settingsKey);
    const QStringList keys = {settingsKey,
                              QStringLiteral("codeEditor/lusl/formatOnSave"),
                              QStringLiteral("codeEditor/lusl/onSemicolon"),
                              QStringLiteral("codeEditor/lusl/onBrace")};
    QMap<QString, QVariant> previous;
    for (const QString& key : keys)
    {
        previous.insert(key, settings.value(key));
    }
    QDialog* dialog = CreateShaderStyleInspector(project.Input, host);
    dialog->show();
    QPushButton* apply = Find<QPushButton>(*dialog, QStringLiteral("applyStyle"));
    QPushButton* reset = Find<QPushButton>(*dialog, QStringLiteral("resetStyle"));
    QLineEdit* value = Find<QLineEdit>(*dialog, QStringLiteral("styleValue"));
    QComboBox* trigger = Find<QComboBox>(*dialog, QStringLiteral("shaderOnSave"));
    REQUIRE(QTest::qWaitFor([apply]() { return apply->isEnabled(); }) == true);
    REQUIRE(value->text() == QStringLiteral("2"));
    value->setText(QStringLiteral("5"));
    QTest::keyClick(value, Qt::Key_Return);
    REQUIRE(QTest::qWaitFor([reset]() { return reset->isEnabled(); }) == true);
    reset->click();
    REQUIRE(QTest::qWaitFor([apply]() { return apply->isEnabled(); }) == true);
    CHECK(value->text() == QStringLiteral("2"));
    trigger->setCurrentIndex(2);
    value->setText(QStringLiteral("8"));
    Find<QPushButton>(*dialog, QStringLiteral("overrideStyle"))->click();
    REQUIRE(QTest::qWaitFor([apply]() { return apply->isEnabled(); }) == true);
    CHECK(QFile::exists(project.Local) == false);
    CHECK(settings.value(settingsKey) == saved);
    apply->click();
    CHECK(dialog->result() == QDialog::Accepted);
    CHECK(settings.value(settingsKey).toInt() == 2);
    const QByteArray local = ReadShaderStyleFile(project.Input.Paths).Bytes;
    CHECK(local == QByteArrayLiteral("IndentWidth: 8\nBasedOnStyle: InheritParentConfig\n"));
    CHECK(QFile::exists(project.Input.Paths.SourcePath) == false);
    for (const QString& key : keys)
    {
        if (previous.value(key).isValid() == true)
        {
            settings.setValue(key, previous.value(key));
        }
        else
        {
            settings.remove(key);
        }
    }
}

TEST_CASE("Shader style inspection explains protected options and refuses a read-only write", "[editor][shader-style]")
{
    StyleProject project;
    ShaderStyleInput& input = project.Input;
    input.Draft += "SortIncludes: true\n";
    const ShaderStylePreview result = PreviewShaderStyle(input);
    REQUIRE(result.IsResolved == true);
    const ShaderStyleOption ignored = result.Options.value(QStringLiteral("SortIncludes"));
    CHECK(ignored.History.first().contains(QStringLiteral("[protected]")) == true);
    CHECK(ignored.History.first().contains(QStringLiteral("Remove")) == true);
    ShaderStyleFile file = ReadShaderStyleFile(input.Paths);
    file.IsWritable = false;
    CHECK(ApplyShaderStyle(input, file, result).contains(QStringLiteral("read-only")) == true);
    CHECK(QFile::exists(project.Local) == false);
    input.Draft = QByteArrayLiteral("IndentWidth: 3\nIndentWidth: 4\n");
    const ShaderStylePreview conflict = PreviewShaderStyle(input);
    CHECK(conflict.IsResolved == false);
    CHECK(conflict.Error.contains(QStringLiteral("Remove the duplicate")) == true);
    CHECK(conflict.Error.contains(QStringLiteral("Shaders/.lusl-format:2")) == true);
}

TEST_CASE("Export writes separate presets for a shader without a file", "[editor][shader-style]")
{
    const bool hasNonNativeDialogs = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
    const QScopeGuard restoreDialogs(
        [hasNonNativeDialogs]() { QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, hasNonNativeDialogs); });
    StyleProject project;
    QWidget host;
    QDialog* dialog = CreateShaderStyleInspector(project.Input, host);
    dialog->show();
    QPushButton* expanded = Find<QPushButton>(*dialog, QStringLiteral("exportExpanded"));
    QPushButton* overrides = Find<QPushButton>(*dialog, QStringLiteral("exportOverrides"));
    const QByteArray local = QByteArrayLiteral("IndentWidth: 8\n");
    Find<QPlainTextEdit>(*dialog, QStringLiteral("styleDraft"))->setPlainText(QString::fromUtf8(local));
    REQUIRE(QTest::qWaitFor([expanded]() { return expanded->isEnabled(); }) == true);
    const auto save = [](QPushButton& inoutButton, const QString& path) {
        inoutButton.click();
        QFileDialog* pickerOrNull = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
        REQUIRE(pickerOrNull != nullptr);
        pickerOrNull->selectFile(path);
        REQUIRE(QMetaObject::invokeMethod(pickerOrNull, "accept") == true);
    };
    save(*overrides, project.Input.Paths.SourcePath);
    CHECK(QFile::exists(project.Input.Paths.SourcePath) == false);
    for (QPushButton* button : {overrides, expanded})
    {
        QFile file(project.Root.filePath(button->objectName() + QStringLiteral(".yaml")));
        save(*button, file.fileName());
        REQUIRE(file.open(QIODevice::ReadOnly) == true);
        project.Input.Draft = file.readAll();
        const ShaderStylePreview preview = PreviewShaderStyle(project.Input);
        REQUIRE(preview.IsResolved == true);
        CHECK(preview.Options.value(QStringLiteral("IndentWidth")).Value == QStringLiteral("8"));
        CHECK(project.Input.Draft == (button == expanded ? preview.Expanded : local));
    }
    dialog->reject();
    CHECK(QFile::exists(project.Local) == false);
}

TEST_CASE("An empty flow style accepts quoted marker overrides and replacements", "[editor][shader-style]")
{
    StyleProject project;
    ShaderStyleInput& input = project.Input;
    input.Draft = QByteArrayLiteral("# {} is an empty mapping\n---\n{ } # local\n");
    const QString key = QStringLiteral("Ludus.Overrides.Disable");
    const QString marker = QStringLiteral("// format: off");
    ShaderStylePreview preview = PreviewShaderStyle(input);
    REQUIRE(preview.IsResolved == true);
    input.Draft = EditShaderStyle(input.Draft, preview, key, marker);
    CHECK(input.Draft ==
          QByteArrayLiteral(
              "# {} is an empty mapping\n---\n{Ludus: {Overrides: {Disable: '// format: off'}} } # local\n"));
    preview = PreviewShaderStyle(input);
    REQUIRE(preview.IsResolved == true);
    const QString decoded = preview.Options.value(key).Value;
    CHECK(decoded == marker);
    CHECK(EditShaderStyle(input.Draft, preview, key, decoded) == input.Draft);
    const QString replacement = QStringLiteral("// don't format: #1");
    input.Draft = EditShaderStyle(input.Draft, preview, key, replacement);
    preview = PreviewShaderStyle(input);
    REQUIRE(preview.IsResolved == true);
    CHECK(preview.Options.value(key).Value == replacement);
    input.Draft = preview.Expanded;
    CHECK(PreviewShaderStyle(input).Options.value(key).Value == replacement);
}
