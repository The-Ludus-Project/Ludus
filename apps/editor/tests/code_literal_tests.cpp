#include "internal/code_editor.h"
#include "internal/code_literal_adjustment.h"
#include "internal/code_literal_values.h"
#include "internal/code_multi_cursor.h"

#include <catch2/catch_test_macros.hpp>

#include <QApplication>
#include <QColor>
#include <QColorDialog>
#include <QCoreApplication>
#include <QMouseEvent>
#include <QPoint>
#include <QPointer>
#include <QRect>
#include <QSignalSpy>
#include <QTest>
#include <QTextCursor>
#include <QTextDocument>

using namespace ludus::editor;
using namespace ludus::foundation;

namespace
{
constexpr int32 WAIT_MILLISECONDS = 2000;

CodeNumberLiteral FindLiteral(const QString& line, const QString& text)
{
    CodeNumberLiteral literal;
    const int32 column = static_cast<int32>(line.indexOf(text));
    REQUIRE(column >= 0);
    REQUIRE(FindCodeNumberLiteral(line, column, literal) == true);
    return literal;
}

QPoint GetPointAt(const CodeEditor& editor, int32 position)
{
    QTextCursor cursor(editor.document());
    cursor.setPosition(position);
    const QRect caret = editor.cursorRect(cursor);
    return {caret.left() + 2, caret.center().y()};
}

void SendMouse(CodeEditor& inoutEditor,
               QEvent::Type type,
               const QPoint& point,
               Qt::MouseButtons buttons,
               Qt::KeyboardModifiers modifiers)
{
    const Qt::MouseButton button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
    QMouseEvent event(type,
                      QPointF(point),
                      QPointF(inoutEditor.viewport()->mapToGlobal(point)),
                      button,
                      buttons,
                      modifiers);
    QApplication::sendEvent(inoutEditor.viewport(), &event);
}

void ShowShader(CodeEditor& inoutEditor, const QString& text)
{
    constexpr int32 WIDTH = 720;
    constexpr int32 HEIGHT = 240;
    inoutEditor.SetLanguage(CodeLanguage::Slang);
    inoutEditor.setPlainText(text);
    inoutEditor.resize(WIDTH, HEIGHT);
    inoutEditor.show();
    QCoreApplication::processEvents();
}
} // namespace

TEST_CASE("number literals are read exactly with their sign slot and suffix", "[editor][code][literal]")
{
    const QString line = QStringLiteral("    float gain = 0.25f; float3 v = x - 0.5 * -1.5; // 3.5");
    const CodeNumberLiteral gain = FindLiteral(line, QStringLiteral("0.25f"));
    CHECK(gain.Units == 25);
    CHECK(gain.Decimals == 2);
    CHECK(gain.HasPoint == true);
    CHECK(gain.Suffix == QStringLiteral("f"));
    CHECK(gain.CanBeNegative == true);
    CHECK(gain.End - gain.Start == 5);
    // After an operand and a binary minus, no sign may be written.
    CHECK(FindLiteral(line, QStringLiteral("0.5 ")).CanBeNegative == false);
    const CodeNumberLiteral negative = FindLiteral(line, QStringLiteral("-1.5"));
    CHECK(negative.Units == -15);
    CHECK(line.mid(negative.Start, negative.End - negative.Start) == QStringLiteral("-1.5"));
    CodeNumberLiteral unchanged;
    unchanged.Units = 7;
    // Digits of identifiers, comments, hexadecimal and exponents are not scrubbed.
    CHECK(FindCodeNumberLiteral(QStringLiteral("float3 v;"), 5, unchanged) == false);
    CHECK(FindCodeNumberLiteral(line, static_cast<int32>(line.indexOf(QStringLiteral("3.5"))), unchanged) == false);
    CHECK(FindCodeNumberLiteral(QStringLiteral("x = 0x1F;"), 5, unchanged) == false);
    CHECK(FindCodeNumberLiteral(QStringLiteral("x = 1e-3;"), 4, unchanged) == false);
    CHECK(FindCodeNumberLiteral(QStringLiteral("x = 1234567890123456.0;"), 4, unchanged) == false);
    CHECK(unchanged.Units == 7);
}

TEST_CASE("a scrub steps the last decimal and keeps the literal's form", "[editor][code][literal]")
{
    const QString line = QStringLiteral("x = 0.25f; y = a - 0.5; z = 3; u = 2u; p = 1.; q = .7;");
    const CodeNumberLiteral gain = FindLiteral(line, QStringLiteral("0.25f"));
    constexpr int32 TWO_STEPS = 2 * CODE_SCRUB_PIXELS_PER_STEP;
    CHECK(ComputeScrubbedCodeNumber(gain, TWO_STEPS, Qt::NoModifier) == QStringLiteral("0.27f"));
    CHECK(ComputeScrubbedCodeNumber(gain, TWO_STEPS + 1, Qt::NoModifier) == QStringLiteral("0.27f"));
    CHECK(ComputeScrubbedCodeNumber(gain, -TWO_STEPS, Qt::NoModifier) == QStringLiteral("0.23f"));
    CHECK(ComputeScrubbedCodeNumber(gain, TWO_STEPS, Qt::ShiftModifier) == QStringLiteral("0.252f"));
    CHECK(ComputeScrubbedCodeNumber(gain, TWO_STEPS, Qt::ControlModifier) == QStringLiteral("0.45f"));
    // A literal that can take a sign crosses zero; one after a binary minus stops at zero.
    constexpr int32 FORTY_STEPS = 40 * CODE_SCRUB_PIXELS_PER_STEP;
    CHECK(ComputeScrubbedCodeNumber(gain, -FORTY_STEPS, Qt::NoModifier) == QStringLiteral("-0.15f"));
    CHECK(ComputeScrubbedCodeNumber(FindLiteral(line, QStringLiteral("0.5;")), -FORTY_STEPS, Qt::NoModifier) ==
          QStringLiteral("0.0"));
    CHECK(ComputeScrubbedCodeNumber(FindLiteral(line, QStringLiteral("3;")), TWO_STEPS, Qt::ShiftModifier) ==
          QStringLiteral("5"));
    CHECK(ComputeScrubbedCodeNumber(FindLiteral(line, QStringLiteral("2u")), -FORTY_STEPS, Qt::NoModifier) ==
          QStringLiteral("0u"));
    CHECK(ComputeScrubbedCodeNumber(FindLiteral(line, QStringLiteral("1.;")), TWO_STEPS, Qt::NoModifier) ==
          QStringLiteral("3."));
    CHECK(ComputeScrubbedCodeNumber(FindLiteral(line, QStringLiteral(".7;")), TWO_STEPS, Qt::NoModifier) ==
          QStringLiteral("0.9"));
}

TEST_CASE("color constructors assigned to a color name are found in Slang and LUSL spellings",
          "[editor][code][literal]")
{
    const QString line = QStringLiteral("float3 baseColor = float3(0.8, 0.1f, 1);");
    const QList<CodeColorLiteral> colors = FindCodeColorLiterals(line);
    REQUIRE(colors.size() == 1);
    CHECK(colors.at(0).Start == line.indexOf(QStringLiteral("float3(")));
    CHECK(colors.at(0).End == line.indexOf(QLatin1Char(';')));
    CHECK(colors.at(0).ComponentCount == 3);
    CHECK(GetCodeNumberValue(colors.at(0).Components[1]) == 0.1);
    CHECK(FindCodeColorLiterals(QStringLiteral("material.SkyColour = float32x4(1.0, 0.5, 0.25, 1.0);")).size() == 1);
    CHECK(FindCodeColorLiterals(QStringLiteral("TINT_COLOR = half3(1, 2, 3);")).size() == 1);
    // Not colors: another name, a comparison, a non-literal argument, a wrong count, a comment.
    for (const QString& other : {QStringLiteral("float3 tint = float3(1, 0, 0);"),
                                 QStringLiteral("if (baseColor == float3(1, 0, 0))"),
                                 QStringLiteral("baseColor = float3(x, 0, 0);"),
                                 QStringLiteral("baseColor = float4(1, 0, 0);"),
                                 QStringLiteral("// baseColor = float3(1, 0, 0);")})
    {
        CHECK(FindCodeColorLiterals(other).isEmpty() == true);
    }
}

TEST_CASE("color aliases and the LinearRgb space mark color literals whatever their names", "[editor][code][literal]")
{
    // Slang: the math.slang aliases, as a declaration's type or as the constructor.
    const QString declared = QStringLiteral("ColorRgb tint = float3(1, 0.5, 0.25);");
    const QList<CodeColorLiteral> colors = FindCodeColorLiterals(declared);
    REQUIRE(colors.size() == 1);
    CHECK(colors.at(0).Start == declared.indexOf(QStringLiteral("float3(")));
    CHECK(colors.at(0).ComponentCount == 3);
    CHECK(FindCodeColorLiterals(QStringLiteral("ColorRgba tint = float4(1, 0, 0, 1);")).at(0).ComponentCount == 4);
    const QString constructed = QStringLiteral("return ColorRgb(0.25, 0.5, 1.0) * gain;");
    REQUIRE(FindCodeColorLiterals(constructed).size() == 1);
    CHECK(FindCodeColorLiterals(constructed).at(0).Start == constructed.indexOf(QStringLiteral("ColorRgb(")));
    CHECK(FindCodeColorLiterals(QStringLiteral("value = ColorRgba(0.5, 0.5, 0.5, 1.0);")).at(0).ComponentCount == 4);
    // LUSL: a vector tagged with the foundation_math.luslh color space.
    CHECK(FindCodeColorLiterals(QStringLiteral("float32x3<LinearRgb> glow = float32x3(1.0, 0.5, 0.25);")).size() == 1);
    CHECK(FindCodeColorLiterals(QStringLiteral("    float32x4<LinearRgb> glow = float32x4(1.0, 0.5, 0.25, 1.0);"))
              .at(0)
              .ComponentCount == 4);
    // Not colors: another space, an untagged vector, a non-literal argument, a wrong count.
    for (const QString& other : {QStringLiteral("float32x3<World> offset = float32x3(1.0, 0.5, 0.25);"),
                                 QStringLiteral("float4 offset = float4(1, 0, 0, 1);"),
                                 QStringLiteral("ColorRgb tint = float3(x, 0, 0);"),
                                 QStringLiteral("return ColorRgb(1, 0, 0, 1);")})
    {
        CHECK(FindCodeColorLiterals(other).isEmpty() == true);
    }
}

TEST_CASE("the picker edits only the annotated one of two identical literals, in one undo step",
          "[editor][code][literal][color-annotation]")
{
    // One literal is annotated as a color, an identical one is an offset: only the first has a
    // swatch, and the picker changes exactly its green channel, as typing that number would.
    const QString slang = QStringLiteral("ColorRgba tint = float4(1.0, 0.0, 0.0, 1.0);\n"
                                         "float4 offset = float4(1.0, 0.0, 0.0, 1.0);\n"
                                         "return tint * offset;\n");
    const QString lusl = QStringLiteral("float32x4<LinearRgb> tint = float32x4(1.0, 0.0, 0.0, 1.0);\n"
                                        "float32x4 offset = float32x4(1.0, 0.0, 0.0, 1.0);\n"
                                        "return tint * offset;\n");
    for (const QString& text : {slang, lusl})
    {
        CodeEditor editor;
        ShowShader(editor, text);
        const int32 tintLine = static_cast<int32>(text.indexOf(QLatin1Char('\n')));
        const int32 tint = static_cast<int32>(text.indexOf(QStringLiteral("(1.0"))) - 1;
        const int32 offset = static_cast<int32>(text.indexOf(QStringLiteral("(1.0"), tintLine)) - 1;
        REQUIRE(QTest::qWaitFor([&]() { return editor.GetColorSwatchRect(tint).isEmpty() == false; },
                                WAIT_MILLISECONDS) == true);
        CHECK(editor.GetColorSwatchRect(offset).isEmpty() == true);
        CHECK(editor.PickColor(offset) == false);

        // The independent text edit: the green component of the annotated literal only.
        QString typed = text;
        typed.replace(text.indexOf(QStringLiteral("0.0"), tint), 3, QStringLiteral("1.0"));
        REQUIRE(editor.PickColor(tint) == true);
        QColorDialog* picker = editor.GetLiteralAdjustment().GetPickerOrNull();
        REQUIRE(picker != nullptr);
        picker->setCurrentColor(QColor(Qt::yellow));
        picker->accept();
        CHECK(editor.toPlainText() == typed);
        CHECK(editor.toPlainText().mid(tintLine) == text.mid(tintLine));
        editor.undo();
        CHECK(editor.toPlainText() == text);

        // A text edit replaces the literal while the picker is open: the stale picker leaves it.
        QSignalSpy failures(&editor, &CodeEditor::UnavailableCommandRequested);
        REQUIRE(editor.PickColor(tint) == true);
        picker = editor.GetLiteralAdjustment().GetPickerOrNull();
        REQUIRE(picker != nullptr);
        // The annotated constructor starts after "= ".
        const int32 start = static_cast<int32>(text.indexOf(QStringLiteral("= "))) + 2;
        QTextCursor cursor(editor.document());
        cursor.setPosition(start);
        cursor.setPosition(static_cast<int32>(text.indexOf(QLatin1Char(';'))), QTextCursor::KeepAnchor);
        cursor.insertText(QStringLiteral("offset.zyxw"));
        const QString replaced = editor.toPlainText();
        picker->setCurrentColor(QColor(Qt::blue));
        CHECK(editor.toPlainText() == replaced);
        CHECK(failures.count() == 1);
        CHECK(editor.IsAdjustingLiteral() == false);
        CHECK(editor.GetLiteralAdjustment().GetPickerOrNull() == nullptr);
    }
}

TEST_CASE("picked colors are written as linear RGB with the intensity and text kept", "[editor][code][literal]")
{
    const QString line = QStringLiteral("glowColor = float3(2.0f,1.0f , 0.5f);");
    const CodeColorLiteral color = FindCodeColorLiterals(line).at(0);
    const float64 intensity = GetCodeColorIntensity(color);
    CHECK(intensity == 2.0);
    // The swatch shows the color over its intensity as sRGB; writing it back is exact to the decimals.
    const QColor display = GetCodeColorDisplay(color, intensity);
    CHECK(display.red() == 255);
    CHECK(display.green() >= 187);
    CHECK(display.green() <= 188);
    CHECK(FormatCodeColorLiteral(line, color, display, intensity) == QStringLiteral("float3(2.0f,1.0f , 0.5f)"));
    CHECK(FormatCodeColorLiteral(line, color, QColor(Qt::black), intensity) ==
          QStringLiteral("float3(0.0f,0.0f , 0.0f)"));
    const QString alphaLine = QStringLiteral("BaseColor = float4(1, 0, 0, 1);");
    const CodeColorLiteral alpha = FindCodeColorLiterals(alphaLine).at(0);
    QColor half = QColor(Qt::white);
    half.setAlphaF(0.5F);
    CHECK(FormatCodeColorLiteral(alphaLine, alpha, half, 1.0) == QStringLiteral("float4(1.0, 1.0, 1.0, 0.5)"));
}

TEST_CASE("Alt+drag on a shader number scrubs it as one undo step", "[editor][code][literal]")
{
    CodeEditor editor;
    const QString text = QStringLiteral("float gain = 0.25;\nfloat other = 1.0;");
    ShowShader(editor, text);
    const int32 literal = static_cast<int32>(text.indexOf(QStringLiteral("0.25")));
    const QPoint press = GetPointAt(editor, literal + 1);
    SendMouse(editor, QEvent::MouseButtonPress, press, Qt::LeftButton, Qt::AltModifier);
    CHECK(editor.IsAdjustingLiteral() == false);
    // Each move past the drag distance writes the value; the view reports the gesture while it runs.
    constexpr int32 STEPS_PER_MOVE = 3;
    const int32 distance = qMax(QApplication::startDragDistance(), STEPS_PER_MOVE * CODE_SCRUB_PIXELS_PER_STEP);
    const int32 steps = distance / CODE_SCRUB_PIXELS_PER_STEP;
    constexpr int32 MOVES = 3;
    for (int32 move = 1; move <= MOVES; ++move)
    {
        SendMouse(editor,
                  QEvent::MouseMove,
                  press + QPoint(move * steps * CODE_SCRUB_PIXELS_PER_STEP, 0),
                  Qt::LeftButton,
                  Qt::AltModifier);
        CHECK(editor.IsAdjustingLiteral() == true);
    }
    constexpr int32 GAIN_UNITS = 25;
    CHECK(editor.toPlainText().startsWith(QStringLiteral("float gain = 0.%1;").arg(GAIN_UNITS + MOVES * steps)) ==
          true);
    CHECK(editor.viewport()->cursor().shape() == Qt::SizeHorCursor);
    SendMouse(editor, QEvent::MouseButtonRelease, press, Qt::NoButton, Qt::AltModifier);
    CHECK(editor.IsAdjustingLiteral() == false);
    CHECK(editor.GetMultiCursor().HasSecondaryCursors() == false);
    editor.undo();
    CHECK(editor.toPlainText() == text);

    // A vertical Alt+drag from a number is still a column selection.
    SendMouse(editor, QEvent::MouseButtonPress, press, Qt::LeftButton, Qt::AltModifier);
    const QPoint below = GetPointAt(editor, static_cast<int32>(text.indexOf(QStringLiteral("1.0"))) + 1);
    SendMouse(editor, QEvent::MouseMove, QPoint(press.x(), below.y()), Qt::LeftButton, Qt::AltModifier);
    SendMouse(editor, QEvent::MouseButtonRelease, below, Qt::NoButton, Qt::AltModifier);
    CHECK(editor.IsAdjustingLiteral() == false);
    CHECK(editor.toPlainText() == text);
    CHECK(editor.GetMultiCursor().HasSecondaryCursors() == true);
}

TEST_CASE("Alt+drag scrubbing is shader-only and leaves read-only views alone", "[editor][code][literal]")
{
    CodeEditor editor;
    const QString text = QStringLiteral("value = 0.25");
    ShowShader(editor, text);
    editor.setReadOnly(true);
    const QPoint press = GetPointAt(editor, static_cast<int32>(text.indexOf(QStringLiteral("0.25"))) + 1);
    SendMouse(editor, QEvent::MouseButtonPress, press, Qt::LeftButton, Qt::AltModifier);
    SendMouse(editor, QEvent::MouseMove, press + QPoint(40, 0), Qt::LeftButton, Qt::AltModifier);
    SendMouse(editor, QEvent::MouseButtonRelease, press, Qt::NoButton, Qt::AltModifier);
    CHECK(editor.toPlainText() == text);
    editor.setReadOnly(false);
    editor.SetLanguage(CodeLanguage::Json);
    SendMouse(editor, QEvent::MouseButtonPress, press, Qt::LeftButton, Qt::AltModifier);
    SendMouse(editor, QEvent::MouseMove, press + QPoint(40, 0), Qt::LeftButton, Qt::AltModifier);
    SendMouse(editor, QEvent::MouseButtonRelease, press, Qt::NoButton, Qt::AltModifier);
    CHECK(editor.toPlainText() == text);
}

TEST_CASE("a color swatch opens the picker; moving in it is one undo step and Cancel restores the text",
          "[editor][code][literal]")
{
    CodeEditor editor;
    const QString text = QStringLiteral("float3 baseColor = float3(1.0, 0.0, 0.0);\n");
    ShowShader(editor, text);
    const int32 constructor = static_cast<int32>(text.indexOf(QStringLiteral("float3(")));
    REQUIRE(QTest::qWaitFor([&]() { return editor.GetColorSwatchRect(constructor).isEmpty() == false; },
                            WAIT_MILLISECONDS) == true);
    const QRect swatch = editor.GetColorSwatchRect(constructor + 3);
    // The swatch sits in the reserved gap, before the constructor's first character.
    CHECK(swatch.right() < GetPointAt(editor, constructor).x());
    CHECK(swatch.left() > GetPointAt(editor, constructor - 1).x());

    QTest::mouseClick(editor.viewport(), Qt::LeftButton, Qt::NoModifier, swatch.center());
    QColorDialog* picker = editor.GetLiteralAdjustment().GetPickerOrNull();
    REQUIRE(picker != nullptr);
    CHECK(picker->currentColor().rgb() == QColor(Qt::red).rgb());
    CHECK(editor.IsAdjustingLiteral() == true);
    picker->setCurrentColor(QColor(Qt::green));
    picker->setCurrentColor(QColor(Qt::blue));
    CHECK(editor.toPlainText() == QStringLiteral("float3 baseColor = float3(0.0, 0.0, 1.0);\n"));
    picker->accept();
    CHECK(editor.IsAdjustingLiteral() == false);
    CHECK(editor.GetLiteralAdjustment().GetPickerOrNull() == nullptr);
    editor.undo();
    CHECK(editor.toPlainText() == text);

    // Cancel writes the original back.
    editor.redo();
    REQUIRE(editor.PickColor(constructor) == true);
    picker = editor.GetLiteralAdjustment().GetPickerOrNull();
    REQUIRE(picker != nullptr);
    picker->setCurrentColor(QColor(Qt::white));
    CHECK(editor.toPlainText() == QStringLiteral("float3 baseColor = float3(1.0, 1.0, 1.0);\n"));
    picker->reject();
    CHECK(editor.toPlainText() == QStringLiteral("float3 baseColor = float3(0.0, 0.0, 1.0);\n"));
    CHECK(editor.IsAdjustingLiteral() == false);
}

TEST_CASE("accepting the native macOS color panel keeps the picked color", "[editor][code][literal]")
{
    CodeEditor editor;
    const QString text = QStringLiteral("float3 baseColor = float3(1.0, 0.0, 0.0);\n");
    ShowShader(editor, text);
    REQUIRE(editor.PickColor(static_cast<int32>(text.indexOf(QStringLiteral("float3(")))) == true);
    const QPointer<QColorDialog> picker = editor.GetLiteralAdjustment().GetPickerOrNull();
    REQUIRE(picker.isNull() == false);
    // The Cocoa panel's accept: colorSelected, then finished Rejected while the panel hides, then
    // finished Accepted.
    Q_EMIT picker->colorSelected(QColor(Qt::blue));
    picker->reject();
    if (picker.isNull() == false)
    {
        Q_EMIT picker->finished(QDialog::Accepted);
    }
    const QString blue = QStringLiteral("float3 baseColor = float3(0.0, 0.0, 1.0);\n");
    CHECK(editor.toPlainText() == blue);
    CHECK(editor.IsAdjustingLiteral() == false);
    CHECK(editor.GetLiteralAdjustment().GetPickerOrNull() == nullptr);
    editor.undo();
    CHECK(editor.toPlainText() == text);
}

TEST_CASE("a color adjustment stops when its text changes under it and says so", "[editor][code][literal]")
{
    CodeEditor editor;
    const QString text = QStringLiteral("baseColor = float3(1.0, 0.0, 0.0);");
    ShowShader(editor, text);
    QSignalSpy failures(&editor, &CodeEditor::UnavailableCommandRequested);
    REQUIRE(editor.PickColor(static_cast<int32>(text.indexOf(QStringLiteral("float3")))) == true);
    QColorDialog* picker = editor.GetLiteralAdjustment().GetPickerOrNull();
    REQUIRE(picker != nullptr);
    // Another edit rewrites the literal while the picker is open.
    QTextCursor cursor(editor.document());
    cursor.setPosition(static_cast<int32>(text.indexOf(QStringLiteral("0.0"))));
    cursor.insertText(QStringLiteral("2"));
    picker->setCurrentColor(QColor(Qt::blue));
    CHECK(editor.toPlainText() == QStringLiteral("baseColor = float3(1.0, 20.0, 0.0);"));
    CHECK(failures.count() == 1);
    CHECK(editor.IsAdjustingLiteral() == false);
    CHECK(editor.GetLiteralAdjustment().GetPickerOrNull() == nullptr);
}
