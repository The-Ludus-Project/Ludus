// Target code line maps (code editor M7, CE14): parsing `ludus render-graph shader-target`
// results and looking up generated and source lines both ways.
#include "internal/render_graph_target_code.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QString>

using namespace ludus::editor;
using ludus::foundation::int32;

namespace
{
QJsonObject MakePayload(const QJsonArray& lines)
{
    return QJsonObject{
        {QStringLiteral("context"), QStringLiteral("Color")},
        {QStringLiteral("stage"), QStringLiteral("fragment")},
        {QStringLiteral("target"), QStringLiteral("metal")},
        {QStringLiteral("entry"), QStringLiteral("PSMain")},
        {QStringLiteral("text"), QStringLiteral("header\nfirst\nsecond\nshared\nwrapper")},
        {QStringLiteral("files"),
         QJsonArray{QJsonObject{{QStringLiteral("file"), QStringLiteral("main_shaders/color.slang")},
                                {QStringLiteral("label"), QStringLiteral("main_shaders/color.slang")}},
                    QJsonObject{{QStringLiteral("file"), QStringLiteral("main_shaders/shared.slang")},
                                {QStringLiteral("label"), QStringLiteral("main_shaders/shared.slang")}},
                    QJsonObject{{QStringLiteral("file"), QString()},
                                {QStringLiteral("label"), QStringLiteral("generated wrapper")}}}},
        {QStringLiteral("lines"), lines},
    };
}

QJsonArray MakeEntry(int32 file, int32 line)
{
    return QJsonArray{file, line};
}
} // namespace

TEST_CASE("Target code maps generated lines to editable sources and back", "[editor][render-graph][target-code]")
{
    RenderGraphTargetCode code;
    QString error;
    REQUIRE(ParseRenderGraphTargetCode(
                MakePayload({QJsonValue::Null, MakeEntry(0, 3), MakeEntry(0, 4), MakeEntry(1, 1), MakeEntry(2, 1)}),
                code,
                error) == true);
    CHECK(code.Context == QStringLiteral("Color"));
    CHECK(code.Target == QStringLiteral("metal"));
    REQUIRE(code.Lines.size() == 5);
    CHECK(code.Lines.at(0).File == -1);

    CHECK(FindRenderGraphTargetLines(code, QStringLiteral("main_shaders/color.slang"), 3) == QList<int32>{1});
    CHECK(FindRenderGraphTargetLines(code, QStringLiteral("main_shaders/shared.slang"), 1) == QList<int32>{3});
    CHECK(FindRenderGraphTargetLines(code, QStringLiteral("main_shaders/color.slang"), 1).isEmpty() == true);
    // The wrapper has no package file, so no source line maps to it.
    CHECK(FindRenderGraphTargetLines(code, QString(), 1).isEmpty() == true);

    QString file = QStringLiteral("unchanged");
    int32 line = -1;
    REQUIRE(GetRenderGraphTargetSource(code, 2, file, line) == true);
    CHECK(file == QStringLiteral("main_shaders/color.slang"));
    CHECK(line == 4);
    file = QStringLiteral("unchanged");
    line = -1;
    CHECK(GetRenderGraphTargetSource(code, 0, file, line) == false);
    CHECK(GetRenderGraphTargetSource(code, 4, file, line) == false);
    CHECK(GetRenderGraphTargetSource(code, 5, file, line) == false);
    CHECK(file == QStringLiteral("unchanged"));
    CHECK(line == -1);
}

TEST_CASE("A target code result whose map does not cover its text is refused", "[editor][render-graph][target-code]")
{
    RenderGraphTargetCode code;
    code.Context = QStringLiteral("previous");
    QString error;
    // One entry short of the five generated lines.
    CHECK(ParseRenderGraphTargetCode(
              MakePayload({QJsonValue::Null, QJsonValue::Null, QJsonValue::Null, QJsonValue::Null}),
              code,
              error) == false);
    CHECK(error.contains(QStringLiteral("every generated line")) == true);
    // A file index the result does not list, a line before the first, and a non-entry.
    for (const QJsonValue& bad : {QJsonValue(MakeEntry(3, 1)), QJsonValue(MakeEntry(0, 0)), QJsonValue(1)})
    {
        error.clear();
        CHECK(ParseRenderGraphTargetCode(
                  MakePayload({QJsonValue::Null, QJsonValue::Null, QJsonValue::Null, QJsonValue::Null, bad}),
                  code,
                  error) == false);
        CHECK(error.isEmpty() == false);
    }
    QJsonObject missing =
        MakePayload({QJsonValue::Null, QJsonValue::Null, QJsonValue::Null, QJsonValue::Null, QJsonValue::Null});
    missing.remove(QStringLiteral("text"));
    CHECK(ParseRenderGraphTargetCode(missing, code, error) == false);
    // A refused result leaves the previous code in place.
    CHECK(code.Context == QStringLiteral("previous"));
}

TEST_CASE("Target Code offers source and assembly targets in order", "[editor][render-graph][target-code]")
{
    REQUIRE(RENDER_GRAPH_TARGET_COUNT == 5);
    CHECK(GetRenderGraphTargetName(0) == QStringLiteral("metal"));
    CHECK(GetRenderGraphTargetName(1) == QStringLiteral("wgsl"));
    CHECK(GetRenderGraphTargetName(2) == QStringLiteral("spirv"));
    CHECK(GetRenderGraphTargetName(3) == QStringLiteral("glsl"));
    CHECK(GetRenderGraphTargetName(4) == QStringLiteral("dxil"));
    CHECK(GetRenderGraphTargetName(RENDER_GRAPH_TARGET_COUNT).isEmpty() == true);
    CHECK(GetRenderGraphTargetLabel(QStringLiteral("spirv")) == QStringLiteral("SPIR-V assembly"));
    CHECK(GetRenderGraphTargetLabel(QStringLiteral("wgsl")) == QStringLiteral("WGSL"));
    CHECK(GetRenderGraphTargetLabel(QStringLiteral("glsl")) == QStringLiteral("GLSL ES"));
    CHECK(GetRenderGraphTargetLabel(QStringLiteral("dxil")) == QStringLiteral("DXIL assembly"));
    CHECK(GetRenderGraphTargetLabel(QStringLiteral("unknown")) == QStringLiteral("unknown"));
}
