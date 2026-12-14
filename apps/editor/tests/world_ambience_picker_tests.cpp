#include "internal/world_ambience.h"
#include "internal/world_ambience_dialog.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::editor;

void WriteFile(const QString& path, const QByteArray& bytes)
{
    REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

QStringList ItemTexts(const QComboBox& box)
{
    QStringList texts;
    for (int i = 0; i < box.count(); ++i)
    {
        texts.append(box.itemText(i));
    }
    return texts;
}

/// Project with two music resources, one sound and one audio source in Audio content.
void WriteAudioProject(const QString& root)
{
    WriteFile(QDir(root).filePath(QStringLiteral("content/catalog.json")), R"({"version":1,"resources":[
        {"id":"music/ambience-scary","kind":"music","path":"scary.json"},
        {"id":"music/opening-ambience","kind":"music","path":"opening.json"},
        {"id":"sound/hit","kind":"sound","path":"hit.json"},
        {"id":"source/bed","kind":"audio-source","path":"bed.wav"}]})");
}
} // namespace

TEST_CASE("World Ambience picker lists project music IDs and round-trips empty and custom values",
          "[world][ambience][ambience-picker]")
{
    const QStringList musicIds{QStringLiteral("music/ambience-scary"), QStringLiteral("music/opening-ambience")};

    SECTION("the list starts with None (silence), then the music IDs")
    {
        WorldAmbienceDialog dialog({}, musicIds, nullptr);
        QComboBox* pickerOrNull = dialog.findChild<QComboBox*>(QStringLiteral("worldAmbienceMusicId"));
        REQUIRE(pickerOrNull != nullptr);
        CHECK(pickerOrNull->isEditable() == true);
        CHECK(ItemTexts(*pickerOrNull) == QStringList{QStringLiteral("None (silence)"),
                                                      QStringLiteral("music/ambience-scary"),
                                                      QStringLiteral("music/opening-ambience")});
        CHECK(pickerOrNull->currentIndex() == 0);
        CHECK(dialog.GetMusicId().isEmpty() == true);
        QDoubleSpinBox* gainOrNull = dialog.findChild<QDoubleSpinBox*>(QStringLiteral("worldAmbienceGain"));
        REQUIRE(gainOrNull != nullptr);
        CHECK(gainOrNull->decimals() == 2);
        CHECK(gainOrNull->text().startsWith(QStringLiteral("1.00")) == true);
    }

    SECTION("choosing a listed music ID saves it")
    {
        WorldAmbienceDialog dialog({}, musicIds, nullptr);
        QComboBox* pickerOrNull = dialog.findChild<QComboBox*>(QStringLiteral("worldAmbienceMusicId"));
        REQUIRE(pickerOrNull != nullptr);
        pickerOrNull->setCurrentIndex(2);
        CHECK(dialog.GetMusicId() == QStringLiteral("music/opening-ambience"));
        const QJsonObject result = dialog.ApplyTo(QJsonObject{});
        const QJsonObject binding = result.value(QStringLiteral("ambience")).toObject();
        CHECK(binding.value(QStringLiteral("cue")).toString() == QStringLiteral("music/opening-ambience"));
        CHECK(binding.value(QStringLiteral("gain")).toDouble() == 1.0);
        CHECK(binding.value(QStringLiteral("fadeMilliseconds")).toInt() == 0);
    }

    SECTION("a saved music ID is shown and kept, with its precise gain")
    {
        const QJsonObject binding{{QStringLiteral("cue"), QStringLiteral("music/ambience-scary")},
                                  {QStringLiteral("gain"), 0.3333},
                                  {QStringLiteral("fadeMilliseconds"), 250}};
        const QJsonObject original{{QStringLiteral("ambience"), binding}};
        WorldAmbienceDialog dialog(binding, musicIds, nullptr);
        CHECK(dialog.GetMusicId() == QStringLiteral("music/ambience-scary"));
        QDoubleSpinBox* gainOrNull = dialog.findChild<QDoubleSpinBox*>(QStringLiteral("worldAmbienceGain"));
        REQUIRE(gainOrNull != nullptr);
        CHECK(gainOrNull->decimals() == 4);
        CHECK(dialog.ApplyTo(original) == original);
    }

    SECTION("a saved ID missing from Audio content stays listed and survives OK")
    {
        const QJsonObject binding{{QStringLiteral("cue"), QStringLiteral("music/retired")},
                                  {QStringLiteral("gain"), 0.5},
                                  {QStringLiteral("fadeMilliseconds"), 0}};
        const QJsonObject original{{QStringLiteral("ambience"), binding}};
        WorldAmbienceDialog dialog(binding, musicIds, nullptr);
        QComboBox* pickerOrNull = dialog.findChild<QComboBox*>(QStringLiteral("worldAmbienceMusicId"));
        REQUIRE(pickerOrNull != nullptr);
        CHECK(pickerOrNull->findText(QStringLiteral("music/retired")) >= 0);
        CHECK(dialog.GetMusicId() == QStringLiteral("music/retired"));
        CHECK(dialog.ApplyTo(original) == original);
    }

    SECTION("a typed custom ID is saved as typed")
    {
        WorldAmbienceDialog dialog({}, musicIds, nullptr);
        QComboBox* pickerOrNull = dialog.findChild<QComboBox*>(QStringLiteral("worldAmbienceMusicId"));
        REQUIRE(pickerOrNull != nullptr);
        pickerOrNull->setFocus();
        pickerOrNull->lineEdit()->selectAll();
        QTest::keyClicks(pickerOrNull->lineEdit(), QStringLiteral("music/custom-loop"));
        CHECK(dialog.GetMusicId() == QStringLiteral("music/custom-loop"));
        CHECK(dialog.ApplyTo(QJsonObject{})
                  .value(QStringLiteral("ambience"))
                  .toObject()
                  .value(QStringLiteral("cue"))
                  .toString() == QStringLiteral("music/custom-loop"));
    }

    SECTION("choosing None (silence) removes the ambience binding")
    {
        const QJsonObject binding{{QStringLiteral("cue"), QStringLiteral("music/opening-ambience")},
                                  {QStringLiteral("gain"), 1},
                                  {QStringLiteral("fadeMilliseconds"), 0}};
        const QJsonObject original{{QStringLiteral("ambience"), binding},
                                   {QStringLiteral("name"), QStringLiteral("w")}};
        WorldAmbienceDialog dialog(binding, musicIds, nullptr);
        dialog.SetMusicId(QString());
        CHECK(dialog.GetMusicId().isEmpty() == true);
        const QJsonObject result = dialog.ApplyTo(original);
        CHECK(result.contains(QStringLiteral("ambience")) == false);
        CHECK(result.value(QStringLiteral("name")).toString() == QStringLiteral("w"));
    }
}

TEST_CASE("World Ambience lists the music saved in the project's Audio content", "[world][ambience][ambience-picker]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    WriteAudioProject(temporary.path());
    CHECK(ListWorldAmbienceMusicIds(temporary.path()) ==
          QStringList{QStringLiteral("music/ambience-scary"), QStringLiteral("music/opening-ambience")});
    CHECK(ListWorldAmbienceMusicIds(QString()).isEmpty() == true);
    QTemporaryDir empty;
    CHECK(ListWorldAmbienceMusicIds(empty.path()).isEmpty() == true);
}
