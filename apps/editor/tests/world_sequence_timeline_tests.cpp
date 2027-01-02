#include "internal/builtin_world.h"
#include "internal/playable_world.h"
#include "internal/preview_viewport.h"
#include "internal/render_graph_extraction.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/sequence_framing.h"
#include "internal/sequence_scene_adapter.h"
#include "internal/sequence_time_text.h"
#include "internal/sequence_timeline_view.h"
#include "internal/viewport_object_interaction.h"
#include "internal/world_document.h"
#include "internal/world_foliage.h"
#include "internal/world_foliage_species.h"
#include "internal/world_sequence_timeline.h"
#include "internal/world_terrain.h"
#include "internal/world_workspace.h"
#include "viewport_fixture.h"

#include <ludus/content/sequence_content/sequence_edit.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/gameplay/playable_world/playable_snapshot.h>
#include <ludus/gameplay/sequencer/scene_extraction.hpp>

#include <ludus/graphics/rhi/rhi.h>

#include <ludus/platform/entropy.h>
#include <ludus/runtime/sequence_capture/plan.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QSlider>
#include <QSpinBox>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

#include <cmath>

namespace
{
using namespace ludus::editor;
using namespace Qt::StringLiterals;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::usize;
namespace math = ludus::foundation::math;
namespace sequence = ludus::content::sequence_content;
namespace sequencer = ludus::gameplay::sequencer;

constexpr uint64 SECOND = sequencer::FLICKS_PER_SECOND;

/// A World of built-in primitives with a timeline and viewport, and no Properties panel at all.
class TimelineFixture final
{
public:
    /// @param hasPresentation Whether the viewport presents images through the GPU.
    explicit TimelineFixture(bool hasPresentation = false)
        : mViewport(&mPreview, nullptr, hasPresentation), Timeline(nullptr)
    {
        REQUIRE(mDirectory.isValid() == true);
        Root = QFileInfo(mDirectory.path()).canonicalFilePath();
        WorldPath = QDir(Root).filePath(QStringLiteral("room.world.json"));
        QByteArray schema;
        REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, mError) == true);
        REQUIRE(World.LoadSchema(schema, mError) == true);
        REQUIRE(World.New(mError) == true);
        QObject::connect(&Interaction(),
                         &ViewportObjectInteraction::PlacementCommitted,
                         &Timeline,
                         &WorldSequenceTimeline::StagePlacement);
        QObject::connect(&Interaction(),
                         &ViewportObjectInteraction::PlacementGestureChanged,
                         &Timeline,
                         &WorldSequenceTimeline::UpdateGesture);
    }

    QString Place(const QString& preset, const QJsonObject& fields, const QString& name = {})
    {
        QString key;
        REQUIRE(CreateWorldObject(World, ludus::platform::GetSystemEntropySource(), preset, key, mError) == true);
        QJsonObject components = World.Entity(key).value("components"_L1).toObject();
        QJsonObject transform = components.value("transform"_L1).toObject();
        for (QJsonObject::const_iterator field = fields.constBegin(); field != fields.constEnd(); ++field)
        {
            transform.insert(field.key(), field.value());
        }
        components.insert("transform"_L1, transform);
        INFO(mError.toStdString());
        REQUIRE(World.Edit(key, components, name.isEmpty() == true ? preset : name, mError) == true);
        return key;
    }

    /// A 32 m terrain covered in conifers, four metres below the origin.
    QString PlacePlantedTerrain()
    {
        constexpr uint64 DOMAIN_ID = 0x1f2e3d4c5b6a7988U;
        constexpr double HEIGHT_METRES = -4;
        QJsonObject recipe;
        for (const QJsonValue value : World.Component(GetTerrainComponentId()).value("properties"_L1).toArray())
        {
            const QJsonObject property = value.toObject();
            recipe.insert(property.value("id"_L1).toString(), property.value("default"_L1));
        }
        recipe.insert("width"_L1, 32);
        recipe.insert("depth"_L1, 32);
        recipe.insert("samples"_L1, 33);
        recipe.insert("minimumElevation"_L1, 0);
        recipe.insert("maximumElevation"_L1, 1);
        recipe.insert("rivers"_L1, false);
        SetTerrainRecipeVersion(recipe);
        TerrainBuild ground;
        WorldFoliageSettings settings;
        ludus::foundation::uint16 layerId = 0;
        REQUIRE(BuildTerrainGround(recipe, ground, mError) == true);
        REQUIRE(ReadWorldFoliage(recipe, settings, mError) == true);
        REQUIRE(AddWorldFoliageLayer(ground.Grid, foliage_species::CONIFER, DOMAIN_ID, settings, layerId, mError) ==
                true);
        settings.Layers.last().Coverage = 1;
        WriteWorldFoliage(settings, recipe);
        QString key;
        REQUIRE(EditWorldTerrain(World, ludus::platform::GetSystemEntropySource(), {}, recipe, key, mError) == true);
        QJsonObject components = World.Entity(key).value("components"_L1).toObject();
        QJsonObject transform = components.value("transform"_L1).toObject();
        transform.insert("y"_L1, HEIGHT_METRES);
        components.insert("transform"_L1, transform);
        REQUIRE(World.Edit(key, components, QStringLiteral("Hills"), mError) == true);
        return key;
    }

    /// Save the World, load its render scene and select an entity, as opening it in the workspace does.
    void Open(const QString& selected)
    {
        QFile file(WorldPath);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(World.Encode()) > 0);
        file.close();
        World.AcknowledgeSave();
        Reload();
        Select(selected);
        Authored = World.Draft();
        SavedWorld = ReadBytes(WorldPath);
    }

    void Reload()
    {
        RenderScene scene;
        INFO(mError.toStdString());
        REQUIRE(RenderScene::Load(Root, World, scene, mError) == true);
        PreviewCamera camera;
        camera.Id = QStringLiteral("fixture-camera");
        camera.Sample.Pose.Position = {0, 0, 20};
        camera.Sample.Lens.Projection = ludus::gameplay::camera::CameraProjection::PerspectiveInfinite;
        camera.Sample.Lens.NearPlane = 0.01F;
        scene.Cameras = {camera};
        REQUIRE(mPreview.SetScene(scene) == true);
        mPreview.Navigate(0, {0, 0}, 1, false);
    }

    void Select(const QString& key)
    {
        mSelected = key;
        Interaction().SetWorld(World, key, true);
        Interaction().SetActive(true);
        Timeline.SetWorld(World, WorldPath, Root, mViewport, mPreview, key, true);
    }

    template <typename Widget>
    Widget& Find(const char* name)
    {
        Widget* widgetOrNull = Timeline.findChild<Widget*>(QString::fromLatin1(name));
        INFO(name);
        REQUIRE(widgetOrNull != nullptr);
        return *widgetOrNull;
    }

    void Trigger(const char* name)
    {
        QAction& action = Find<QAction>(name);
        INFO(name);
        REQUIRE(action.isEnabled() == true);
        action.trigger();
    }

    /// Seek by typing a time.
    void Seek(const QString& time)
    {
        QLineEdit& field = Find<QLineEdit>("worldSequenceTick");
        field.setText(time);
        Q_EMIT field.editingFinished();
    }

    /// Pose the selection as a finished gizmo drag does.
    void Pose(const QString& member, const QJsonArray& values)
    {
        QJsonObject placement = Interaction().GetCurrentPlacement();
        placement.insert(member, values);
        // A pose equal to the sampled one still keys the channel it names.
        const QStringList members{QStringLiteral("rotation"), QStringLiteral("position"), QStringLiteral("scale")};
        Find<QComboBox>("worldSequenceChannel").setCurrentIndex(static_cast<int>(members.indexOf(member)));
        Timeline.StagePlacement(mSelected, placement);
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
    void PoseKey(const QString& time, const QString& member, const QJsonArray& values)
    {
        Seek(time);
        Pose(member, values);
        Find<QPushButton>("worldSequenceKey").click();
    }

    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
    QTreeWidgetItem& Row(SequenceItemKind kind, const QString& text, const QString& parent = {})
    {
        QTreeWidget& outline = Find<QTreeWidget>("worldSequenceOutline");
        for (QTreeWidgetItemIterator row(&outline); *row != nullptr; ++row)
        {
            const bool isNamed = (*row)->text(0) == text || (*row)->text(1) == text;
            const bool isUnder =
                parent.isEmpty() == true ||
                ((*row)->parent() != nullptr && (*row)->parent()->text(0).startsWith(parent + " ("_L1) == true);
            if ((*row)->data(0, Qt::UserRole).toInt() == static_cast<int>(kind) && isNamed == true && isUnder == true)
            {
                return **row;
            }
        }
        QStringList rows;
        for (QTreeWidgetItemIterator row(&outline); *row != nullptr; ++row)
        {
            rows.append(QStringList{(*row)->text(0), (*row)->text(1), (*row)->text(2)}.join(" | "_L1));
        }
        FAIL("No timeline row " << text.toStdString() << " in\n" << rows.join('\n'_L1).toStdString());
        return *outline.invisibleRootItem();
    }

    void SelectRow(SequenceItemKind kind, const QString& text, const QString& parent = {})
    {
        Find<QTreeWidget>("worldSequenceOutline").setCurrentItem(&Row(kind, text, parent));
    }

    SequenceTimelineView& View()
    {
        return Find<SequenceTimelineView>("worldSequenceView");
    }

    math::Affine3 Sampled(const QString& key)
    {
        const RenderScene scene = mPreview.MakeSequencePreviewScene();
        for (const PreviewObject& object : scene.Objects)
        {
            if (object.Id == key)
            {
                return object.Transform;
            }
        }
        FAIL("No object " << key.toStdString());
        return {};
    }

    /// What is saved is what capture reads, so compare against a fresh read of the file.
    sequence::SequenceDocument Save(const char* name = "clip.luseq.json")
    {
        const QString path = QDir(Root).filePath(QString::fromLatin1(name));
        REQUIRE(Timeline.SaveSequence(path) == true);
        EditorSequenceSource saved;
        REQUIRE(WorldSequenceTimeline::ReadProjectSequence(Root, path, saved, mError) == true);
        return ludus::foundation::Move(saved.Document);
    }

    void OpenClip(const char* name)
    {
        const QString path = QDir(Root).filePath(QString::fromLatin1(name));
        EditorSequenceSource saved;
        REQUIRE(WorldSequenceTimeline::ReadProjectSequence(Root, path, saved, mError) == true);
        REQUIRE(Timeline.OpenSequence(path, saved) == true);
    }

    QString ProblemText()
    {
        return Find<QLabel>("worldSequenceProblem").text();
    }

    void CheckWorldUnchanged()
    {
        CHECK(World.Draft() == Authored);
        CHECK(World.Dirty() == false);
        CHECK(ReadBytes(WorldPath) == SavedWorld);
    }

    static QByteArray ReadBytes(const QString& path)
    {
        QFile file(path);
        REQUIRE(file.open(QIODevice::ReadOnly) == true);
        return file.readAll();
    }

    ViewportObjectInteraction& Interaction()
    {
        return mViewport.GetObjectInteraction();
    }
    RenderPreview& Preview()
    {
        return mPreview;
    }
    PreviewViewport& Viewport()
    {
        return mViewport;
    }

    QString Root;
    QString WorldPath;
    WorldDocument World;
    QJsonObject Authored;
    QByteArray SavedWorld;

private:
    QTemporaryDir mDirectory;
    QString mError;
    QString mSelected;
    RenderPreview mPreview;
    PreviewViewport mViewport;

public:
    WorldSequenceTimeline Timeline;
};

/// Reopen the editor's saved document and compare quarter-second seeks with the export plan.
void CheckCaptureSamples(TimelineFixture& inoutFixture, const QString& subject = {})
{
    namespace capture = ludus::runtime::sequence_capture;
    using Status = capture::SequenceCaptureStatus;
    const sequence::SequenceDocument saved = inoutFixture.Save();
    inoutFixture.OpenClip("clip.luseq.json");
    RenderPreview& preview = inoutFixture.Preview();
    SequenceSceneAdapter adapter;
    adapter.Capture(inoutFixture.World, preview.Scene(), saved.World);
    sequence::SequenceDefinitionView definition;
    REQUIRE(sequence::TryMakeSequenceDefinition(saved, definition) == sequence::SequenceContentStatus::Success);
    capture::SequenceCapturePlan plan;
    capture::SequenceCaptureDiagnostic diagnostic;
    constexpr uint32 RATE = 4;
    const capture::SequenceCaptureSettings settings
    {
        .Rate = {RATE, 1},
        .Width = 320,
        .Height = 180,
        .Limits = sequence::GetSequenceContentLimits(),
    };
    REQUIRE(capture::TryPrepareSequenceCapture(definition.GetDefinition(),
                                               adapter.GetCatalog(),
                                               settings,
                                               plan,
                                               diagnostic) == Status::Success);
    QComboBox& view = inoutFixture.Find<QComboBox>("worldSequenceCameraView");
    view.setCurrentIndex(1);
    Q_EMIT view.activated(1);
    REQUIRE(preview.IsShowingSequenceCamera() == true);
    ludus::foundation::Array<sequencer::SequenceTargetOverride> overrides;
    REQUIRE(overrides.TryResize(plan.GetScene().GetOverrideCount()) == true);
    // New clips keep the key at two seconds inside the half-open playback range.
    REQUIRE(plan.GetFrameCount() == 2 * RATE + 1);
    for (uint64 ordinal = 0; ordinal < plan.GetFrameCount(); ++ordinal)
    {
        CAPTURE(ordinal);
        inoutFixture.Seek(QStringLiteral("%1 t").arg(ordinal * SECOND / RATE));
        capture::SequenceCaptureFrame frame;
        REQUIRE(capture::TryGetSequenceCaptureFrame(plan, ordinal, frame) == Status::Success);
        CHECK(frame.Camera.Pose == preview.GetVisibleCameraSample().Pose);
        if (subject.isEmpty() == false)
        {
            REQUIRE(capture::TryExtractSequenceCaptureOverrides(plan,
                                                                ordinal,
                                                                {overrides.GetData(), overrides.GetSize()}) ==
                    Status::Success);
            bool hasSubject = false;
            for (const sequencer::SequenceTargetOverride& pose : overrides)
            {
                if (pose.TargetIndex == adapter.FindTarget(subject))
                {
                    hasSubject = true;
                    CHECK(pose.LocalToWorld == inoutFixture.Sampled(subject));
                }
            }
            CHECK(hasSubject == true);
        }
    }
}

/// Answer the next modal prompt; an empty optional presses Escape.
void AnswerPrompt(QObject& inoutContext, const QString& text, bool isAccepted)
{
    QTimer::singleShot(0, &inoutContext, [text, isAccepted]() {
        QInputDialog* dialogOrNull = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
        REQUIRE(dialogOrNull != nullptr);
        dialogOrNull->setTextValue(text);
        if (isAccepted == true)
        {
            dialogOrNull->accept();
        }
        else
        {
            QTest::keyClick(dialogOrNull, Qt::Key_Escape);
        }
    });
}

void CheckNear(const math::Affine3& actual, const math::Affine3& expected)
{
    constexpr double MARGIN = 1e-4;
    for (usize column = 0; column < 3; ++column)
    {
        CHECK(math::Length(actual.Columns[column] - expected.Columns[column]) == Catch::Approx(0).margin(MARGIN));
    }
    CHECK(math::Length(actual.Translation - expected.Translation) == Catch::Approx(0).margin(MARGIN));
}

const sequence::SequenceTrackRecord&
TrackOf(const sequence::SequenceDocument& document, sequencer::SequenceChannel channel, usize occurrence = 0)
{
    for (const sequence::SequenceTrackRecord& track : document.Tracks)
    {
        if (track.Channel == channel && occurrence-- == 0)
        {
            return track;
        }
    }
    FAIL("No such track");
    return document.Tracks[0];
}

QList<uint64> KeyTicks(const sequence::SequenceDocument& document, uint64 trackId)
{
    QList<uint64> ticks;
    const usize trackIndex = sequence::FindSequenceTrack(document, trackId);
    sequence::SequenceKey key;
    for (usize index = 0; sequence::TryGetSequenceKey(document, trackIndex, index, key) == true; ++index)
    {
        ticks.append(key.Tick);
    }
    return ticks;
}
/// What the generator dialog offered and reported while easing one track.
struct EaseOutcome final
{
    QString Offered;
    QString Report;
};

/// Ease a track through the generator dialog and apply it. Empty poses keep the offered text.
EaseOutcome EaseTrack(TimelineFixture& inoutFixture, const QString& row, const QString& poses = {})
{
    inoutFixture.SelectRow(SequenceItemKind::Track, row);
    QToolButton& edit = inoutFixture.Find<QToolButton>("worldSequenceEditMenu");
    Q_EMIT edit.menu()->aboutToShow();
    EaseOutcome outcome;
    bool isApplied = false;
    QTimer::singleShot(0, &inoutFixture.Timeline, [&]() {
        QWidget* dialogOrNull = QApplication::activeModalWidget();
        if (dialogOrNull == nullptr)
        {
            return;
        }
        QComboBox& mode = inoutFixture.Find<QComboBox>("sequenceGeneratorMode");
        mode.setCurrentIndex(mode.findText(QStringLiteral("Ease between poses"), Qt::MatchStartsWith));
        QPlainTextEdit& controls = inoutFixture.Find<QPlainTextEdit>("sequenceControls");
        outcome.Offered = controls.toPlainText();
        if (poses.isEmpty() == false)
        {
            controls.setPlainText(poses);
        }
        inoutFixture.Find<QPushButton>("sequenceGeneratePreview").click();
        const QLabel& report = inoutFixture.Find<QLabel>("sequenceGeneratorReport");
        outcome.Report = report.text();
        // The dialog grows with its report instead of clipping it.
        QCoreApplication::sendPostedEvents(dialogOrNull, QEvent::LayoutRequest);
        CHECK(report.height() >= report.heightForWidth(report.width()));
        QPushButton& apply = inoutFixture.Find<QPushButton>("sequenceGenerateApply");
        isApplied = apply.isEnabled();
        if (isApplied == true)
        {
            apply.click();
        }
        else
        {
            dialogOrNull->close();
        }
    });
    inoutFixture.Trigger("worldSequenceGenerate");
    INFO(outcome.Report.toStdString());
    REQUIRE(isApplied == true);
    return outcome;
}
} // namespace

/// Answer the next confirmation: click its action, or press Return on the default button, which must be Cancel.
void AnswerConfirmation(QObject& inoutContext, const QString& expectedDetails, bool isAccepted)
{
    QTimer::singleShot(0, &inoutContext, [expectedDetails, isAccepted]() {
        QMessageBox* dialogOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        REQUIRE(dialogOrNull != nullptr);
        CHECK(dialogOrNull->defaultButton() == dialogOrNull->button(QMessageBox::Cancel));
        INFO(dialogOrNull->informativeText().toStdString());
        CHECK(dialogOrNull->informativeText().contains(expectedDetails) == true);
        for (QAbstractButton* button : dialogOrNull->buttons())
        {
            if (isAccepted == true && dialogOrNull->buttonRole(button) == QMessageBox::AcceptRole)
            {
                button->click();
                return;
            }
        }
        QTest::keyClick(dialogOrNull, Qt::Key_Return);
    });
}

TEST_CASE("Sequence times are written and read exactly in every timeline unit",
          "[editor][world][sequence-timeline][sequence-time]")
{
    const SequenceTimeUnit seconds{ .Kind = SequenceTimeUnitKind::Seconds, .Rate = {60} };
    const SequenceTimeUnit ticks{ .Kind = SequenceTimeUnitKind::Ticks, .Rate = {60} };
    CHECK(FormatSequenceTime(SECOND * 3 / 2, SECOND, seconds) == QStringLiteral("1.5 s"));
    CHECK(FormatSequenceTime(1, SECOND, seconds).startsWith(QStringLiteral("≈")) == true);
    CHECK(FormatSequenceTime(12, SECOND, ticks) == QStringLiteral("12 t"));
    // Thanks to Horvath and the Facebook Flicks contributors: every grid here lands on whole flicks.
    for (const sequencer::SequenceFrameRate rate :
         {sequencer::SequenceFrameRate{24}, {24'000, 1001}, {30'000, 1001}, {60}, {90}})
    {
        const SequenceTimeUnit frames{ .Kind = SequenceTimeUnitKind::Frames, .Rate = rate };
        uint64 tick = 0;
        for (int frame = 1; frame <= 200; ++frame)
        {
            tick = StepSequenceFrame(tick, SECOND, frames, true);
            const QString text = QStringLiteral("%1 f").arg(frame);
            REQUIRE(FormatSequenceTime(tick, SECOND, frames) == text);
            SequenceTimeText parsed;
            REQUIRE(TryParseSequenceTime(text, SECOND, frames, parsed) == SequenceTimeParse::Exact);
            REQUIRE(parsed.Tick == tick);
        }
        CHECK(StepSequenceFrame(tick, SECOND, frames, false) < tick);
        CHECK(SnapSequenceFrame(tick + 1, SECOND, frames) == tick);
        CHECK(StepSequenceFrame(tick + 1, SECOND, frames, false) == tick);
        CHECK(StepSequenceFrame(0, SECOND, frames, false) == 0);
    }
    constexpr uint32 AUDIO_RATE = 48'000;
    SequenceTimeText time;
    CHECK(TryParseSequenceTime(QStringLiteral("0.5"), AUDIO_RATE, seconds, time) == SequenceTimeParse::Exact);
    CHECK(time.Tick == AUDIO_RATE / 2);
    CHECK(TryParseSequenceTime(QStringLiteral("-12 f"),
                               AUDIO_RATE,
                               {
                                   .Rate = {24},
                               },
                               time) == SequenceTimeParse::Exact);
    CHECK(time.Tick == AUDIO_RATE / 2);
    CHECK(time.IsNegative == true);
    CHECK(TryParseSequenceTime(QStringLiteral("0.00001 s"), AUDIO_RATE, seconds, time) ==
          SequenceTimeParse::BetweenTicks);
    for (const char* text : {"", "s", "1.2.3", "one", "1e9", "99999999999999999999"})
    {
        CHECK(TryParseSequenceTime(QString::fromLatin1(text), AUDIO_RATE, seconds, time) == SequenceTimeParse::Invalid);
    }
    // A timebase coarser than the frame rate still steps, and never past the next representable time.
    const SequenceTimeUnit fast{ .Kind = SequenceTimeUnitKind::Frames, .Rate = {120} };
    CHECK(StepSequenceFrame(3, 24, fast, true) == 4);
    CHECK(StepSequenceFrame(3, 24, fast, false) == 2);
}

TEST_CASE("A generated middle pose previews, compares and commits as one edit",
          "[editor][world][sequence-timeline][generator]")
{
    TimelineFixture fixture;
    const QString cube = fixture.Place(QStringLiteral("Cube"), {});
    fixture.Open(cube);
    fixture.Timeline.CreateSequence();
    fixture.Trigger("worldSequenceAddCamera");
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {0, 0, 0});
    fixture.PoseKey(QStringLiteral("2 s"), QStringLiteral("position"), {4, 0, 0});
    const uint64 track = TrackOf(fixture.Save(), sequencer::SequenceChannel::Translation).TrackId;
    fixture.Seek(QStringLiteral("0.5 s"));
    fixture.SelectRow(SequenceItemKind::Track, QStringLiteral("Position"));
    QToolButton& edit = fixture.Find<QToolButton>("worldSequenceEditMenu");
    Q_EMIT edit.menu()->aboutToShow();
    QString report;
    bool hasCandidate = false;
    bool hasOriginal = false;
    bool hasRetainedComparison = false;
    QTimer::singleShot(0, &fixture.Timeline, [&]() {
        QWidget* dialogOrNull = QApplication::activeModalWidget();
        if (dialogOrNull == nullptr)
        {
            return;
        }
        QPlainTextEdit& controls = fixture.Find<QPlainTextEdit>("sequenceControls");
        QPushButton& preview = fixture.Find<QPushButton>("sequenceGeneratePreview");
        QPushButton& apply = fixture.Find<QPushButton>("sequenceGenerateApply");
        QCheckBox& compare = fixture.Find<QCheckBox>("sequenceGeneratorOriginal");
        const QString poses = QStringLiteral("0 s: 0, 0, 0\n0.5 s: 1, 3, 0\n2 s: 4, 0, 0");
        controls.setPlainText(poses);
        preview.click();
        report = fixture.Find<QLabel>("sequenceGeneratorReport").text();
        hasCandidate = apply.isEnabled() == true && fixture.Sampled(cube).Translation.Y == 3;
        compare.click();
        hasOriginal = fixture.Sampled(cube).Translation.Y == 0;
        controls.appendPlainText(QStringLiteral("2 s: 5, 0, 0"));
        preview.click();
        compare.click();
        hasRetainedComparison = apply.isEnabled() == false && fixture.Sampled(cube).Translation.Y == 3;
        controls.setPlainText(poses);
        preview.click();
        if (apply.isEnabled() == true)
        {
            apply.click();
        }
        else
        {
            dialogOrNull->close();
        }
    });
    fixture.Trigger("worldSequenceGenerate");
    INFO(report.toStdString());
    REQUIRE(hasCandidate == true);
    CHECK(hasOriginal == true);
    CHECK(hasRetainedComparison == true);
    CHECK(fixture.Sampled(cube).Translation.Y == 3);
    const sequence::SequenceDocument saved = fixture.Save();
    CHECK(KeyTicks(saved, track) == QList<uint64>{0, SECOND / 2, 2 * SECOND});
    CHECK(TrackOf(saved, sequencer::SequenceChannel::Translation).Generation.View().starts_with("v1 poses") == true);
    fixture.Seek(QStringLiteral("0.25 s"));
    CHECK(fixture.Sampled(cube).Translation.Y == Catch::Approx(1.5));
    fixture.Seek(QStringLiteral("1.25 s"));
    CHECK(fixture.Sampled(cube).Translation.Y == Catch::Approx(1.5));
    fixture.Trigger("worldSequenceUndoKey");
    CHECK(KeyTicks(fixture.Save(), track) == QList<uint64>{0, 2 * SECOND});
    fixture.Trigger("worldSequenceRedoKey");
    fixture.PoseKey(QStringLiteral("0.5 s"), QStringLiteral("position"), {1, 5, 0});
    CHECK(KeyTicks(fixture.Save(), track) == KeyTicks(saved, track));
    fixture.OpenClip("clip.luseq.json");
    fixture.Seek(QStringLiteral("0.5 s"));
    CHECK(fixture.Sampled(cube).Translation.Y == 5);
    fixture.Seek(QStringLiteral("0 s"));
    CHECK(fixture.Sampled(cube).Translation.X == 0);
    fixture.Seek(QStringLiteral("2 s"));
    CHECK(fixture.Sampled(cube).Translation.X == 4);
    CheckCaptureSamples(fixture, cube);
}

TEST_CASE("An eased hinge starts and stops gently and can be eased again from its poses",
          "[editor][world][sequence-timeline][generator]")
{
    TimelineFixture fixture;
    const QString cube = fixture.Place(QStringLiteral("Cube"), {});
    fixture.Open(cube);
    fixture.Timeline.CreateSequence();
    fixture.Trigger("worldSequenceAddCamera");
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("rotation"), {0, 0, 0});
    fixture.PoseKey(QStringLiteral("2 s"), QStringLiteral("rotation"), {0, 80, 0});
    const uint64 track = TrackOf(fixture.Save(), sequencer::SequenceChannel::Rotation).TrackId;
    const auto turned = [&](const QString& time) {
        fixture.Seek(time);
        const math::Vector3 side = fixture.Sampled(cube).Columns[0];
        return math::RadiansToDegrees(math::Atan2(-side.Z, side.X));
    };
    CHECK(turned(QStringLiteral("0.5 s")) == Catch::Approx(20).margin(0.01));
    const EaseOutcome first = EaseTrack(fixture, QStringLiteral("Rotation"));
    CHECK(first.Report.contains(QStringLiteral("Rests at 2 poses")) == true);
    const sequence::SequenceDocument eased = fixture.Save();
    const QList<uint64> ticks = KeyTicks(eased, track);
    CHECK(ticks.size() > 4);
    CHECK(ticks.first() == 0);
    CHECK(ticks.last() == 2 * SECOND);
    CHECK(TrackOf(eased, sequencer::SequenceChannel::Rotation).Generation.View().starts_with("v1 ease") == true);
    // u²(3 - 2u) reaches 5/32 of the turn after a quarter of the time, where a linear swing is at 1/4.
    CHECK(turned(QStringLiteral("0.5 s")) == Catch::Approx(12.5).margin(0.12));
    CHECK(turned(QStringLiteral("1 s")) == Catch::Approx(40).margin(0.12));
    CHECK(turned(QStringLiteral("2 s")) == Catch::Approx(80).margin(0.01));
    fixture.OpenClip("clip.luseq.json");
    CHECK(turned(QStringLiteral("0.5 s")) == Catch::Approx(12.5).margin(0.12));
    // Easing again offers the two poses, not the inserted keys, so changing the open pose keeps one smooth swing.
    const EaseOutcome second =
        EaseTrack(fixture, QStringLiteral("Rotation"), QStringLiteral("0 s: 0, 0, 0\n2 s: 0, 64, 0"));
    CHECK(second.Offered.count('\n'_L1) == 1);
    CHECK(turned(QStringLiteral("0.5 s")) == Catch::Approx(10).margin(0.12));
    fixture.Trigger("worldSequenceUndoKey");
    CHECK(KeyTicks(fixture.Save(), track) == ticks);
    CHECK(turned(QStringLiteral("2 s")) == Catch::Approx(80).margin(0.01));
    CheckCaptureSamples(fixture, cube);
}

TEST_CASE("Easing keeps a Step jump and never drops a pose edited on the timeline",
          "[editor][world][sequence-timeline][generator]")
{
    TimelineFixture fixture;
    const QString cube = fixture.Place(QStringLiteral("Cube"), {});
    fixture.Open(cube);
    fixture.Timeline.CreateSequence();
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {0, 0, 0});
    fixture.PoseKey(QStringLiteral("0.5 s"), QStringLiteral("position"), {1, 0, 0});
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("position"), {5, 0, 0});
    fixture.PoseKey(QStringLiteral("2 s"), QStringLiteral("position"), {8, 0, 0});
    const uint64 track = TrackOf(fixture.Save(), sequencer::SequenceChannel::Translation).TrackId;
    // Selecting the row, as a click does, also enables the key fields.
    fixture.SelectRow(SequenceItemKind::Key, QStringLiteral("0.5 s"));
    QComboBox& blend = fixture.Find<QComboBox>("worldSequenceKeyBlend");
    blend.setCurrentIndex(blend.findText(QStringLiteral("Step")));
    Q_EMIT blend.activated(blend.currentIndex());

    // Editing the values in the dialog keeps the blend of the pose at that time.
    const EaseOutcome first = EaseTrack(fixture,
                                        QStringLiteral("Position"),
                                        QStringLiteral("0 s: 0, 0, 0\n0.5 s: 2, 0, 0\n1 s: 5, 0, 0\n2 s: 8, 0, 0"));
    CHECK(first.Report.contains(QStringLiteral("linear and step")) == true);
    const QList<uint64> ticks = KeyTicks(fixture.Save(), track);
    CHECK(ticks.indexOf(SECOND) == ticks.indexOf(SECOND / 2) + 1);
    fixture.Seek(QStringLiteral("0.75 s"));
    CHECK(fixture.Sampled(cube).Translation.X == 2);
    fixture.Seek(QStringLiteral("1.25 s"));
    CHECK(fixture.Sampled(cube).Translation.X == Catch::Approx(5 + 3 * 5.0 / 32).margin(0.011));

    // A pose whose value changed on the timeline is still one of the offered poses.
    fixture.SelectRow(SequenceItemKind::Key, QStringLiteral("2 s"));
    QLineEdit& value = fixture.Find<QLineEdit>("worldSequenceKeyValue");
    value.setText(QStringLiteral("9, 0, 0"));
    QTest::keyClick(&value, Qt::Key_Return);
    const EaseOutcome second = EaseTrack(fixture, QStringLiteral("Position"));
    CHECK(second.Offered.count('\n'_L1) == 3);
    CHECK(second.Offered.contains(QStringLiteral("9, 0, 0")) == true);
    fixture.Seek(QStringLiteral("1.25 s"));
    CHECK(fixture.Sampled(cube).Translation.X == Catch::Approx(5 + 4 * 5.0 / 32).margin(0.011));

    // Moving a pose leaves its recorded time stale. Offering only the others would delete the moved pose.
    fixture.SelectRow(SequenceItemKind::Key, QStringLiteral("0.5 s"));
    QLineEdit& time = fixture.Find<QLineEdit>("worldSequenceKeyTime");
    time.setText(QStringLiteral("0.6 s"));
    QTest::keyClick(&time, Qt::Key_Return);
    const QList<uint64> moved = KeyTicks(fixture.Save(), track);
    REQUIRE(moved.contains(SECOND * 3 / 5) == true);
    const EaseOutcome third = EaseTrack(fixture, QStringLiteral("Position"));
    CHECK(third.Offered.count('\n'_L1) == moved.size() - 1);
    CHECK(KeyTicks(fixture.Save(), track).contains(SECOND * 3 / 5) == true);
}

TEST_CASE("Anticipation stays within its lead and pins the main motion",
          "[editor][world][sequence-timeline][generator]")
{
    TimelineFixture fixture;
    const QString cube = fixture.Place(QStringLiteral("Cube"), {});
    fixture.Open(cube);
    fixture.Timeline.CreateSequence();
    fixture.Trigger("worldSequenceAddCamera");
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {-2, 0, 0});
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("position"), {0, 0, 0});
    fixture.PoseKey(QStringLiteral("2 s"), QStringLiteral("position"), {5, 0, 0});
    const uint64 track = TrackOf(fixture.Save(), sequencer::SequenceChannel::Translation).TrackId;
    fixture.Seek(QStringLiteral("0.75 s"));
    fixture.View().SetSelection({ .Kind = SequenceItemKind::Key, .Id = track, .Tick = SECOND });
    QToolButton& edit = fixture.Find<QToolButton>("worldSequenceEditMenu");
    Q_EMIT edit.menu()->aboutToShow();
    bool hasRejection = false;
    QString report;
    QTimer::singleShot(0, &fixture.Timeline, [&]() {
        QWidget* dialogOrNull = QApplication::activeModalWidget();
        if (dialogOrNull == nullptr)
        {
            return;
        }
        QComboBox& mode = fixture.Find<QComboBox>("sequenceGeneratorMode");
        mode.setCurrentIndex(mode.count() - 1);
        QLineEdit& duration = fixture.Find<QLineEdit>("sequenceGeneratorDuration");
        QPushButton& preview = fixture.Find<QPushButton>("sequenceGeneratePreview");
        QPushButton& apply = fixture.Find<QPushButton>("sequenceGenerateApply");
        duration.setText(QStringLiteral("1 s"));
        preview.click();
        hasRejection = apply.isEnabled() == false;
        duration.setText(QStringLiteral("0.5 s"));
        preview.click();
        report = fixture.Find<QLabel>("sequenceGeneratorReport").text();
        if (apply.isEnabled() == true)
        {
            apply.click();
        }
        else
        {
            dialogOrNull->close();
        }
    });
    fixture.Trigger("worldSequenceGenerate");
    INFO(report.toStdString());
    REQUIRE(hasRejection == true);
    REQUIRE(KeyTicks(fixture.Save(), track) == QList<uint64>{0, SECOND / 2, 3 * SECOND / 4, SECOND, 2 * SECOND});
    fixture.Seek(QStringLiteral("0.25 s"));
    CHECK(fixture.Sampled(cube).Translation.X == Catch::Approx(-1.5));
    fixture.Seek(QStringLiteral("0.75 s"));
    CHECK(fixture.Sampled(cube).Translation.X == Catch::Approx(-1));
    fixture.Seek(QStringLiteral("1 s"));
    CHECK(fixture.Sampled(cube).Translation.X == 0);
    fixture.Seek(QStringLiteral("1.5 s"));
    CHECK(fixture.Sampled(cube).Translation.X == Catch::Approx(2.5));
    fixture.Trigger("worldSequenceUndoKey");
    CHECK(KeyTicks(fixture.Save(), track) == QList<uint64>{0, SECOND, 2 * SECOND});
    fixture.Trigger("worldSequenceRedoKey");
    CheckCaptureSamples(fixture, cube);
}

TEST_CASE("A held arc previews distance timing and refuses a low crossing before replacement",
          "[editor][world][sequence-timeline][generator]")
{
    TimelineFixture fixture;
    const QString cube = fixture.Place(QStringLiteral("Cube"), {});
    fixture.Open(cube);
    fixture.Timeline.CreateSequence();
    fixture.Trigger("worldSequenceAddCamera");
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {0, 0, 0});
    fixture.PoseKey(QStringLiteral("2 s"), QStringLiteral("position"), {8, 0, 0});
    fixture.Seek(QStringLiteral("0.5 s"));
    fixture.SelectRow(SequenceItemKind::Track, QStringLiteral("Position"));
    QToolButton& edit = fixture.Find<QToolButton>("worldSequenceEditMenu");
    Q_EMIT edit.menu()->aboutToShow();
    QString report;
    bool hasRejected = false;
    bool hasRetained = false;
    math::Vector3 authored;
    math::Vector3 uniform;
    QTimer::singleShot(0, &fixture.Timeline, [&]() {
        QWidget* dialogOrNull = QApplication::activeModalWidget();
        if (dialogOrNull == nullptr)
        {
            return;
        }
        QComboBox& mode = fixture.Find<QComboBox>("sequenceGeneratorMode");
        mode.setCurrentIndex(2);
        fixture.Find<QLineEdit>("sequenceGeneratorDuration").setText(QStringLiteral("2 s"));
        fixture.Find<QPlainTextEdit>("sequenceControls")
            .setPlainText(QStringLiteral("0 s: 0, 0, 0\n0.25 s: 0, 0, 0\n0.5 s: 0.25, 0.25, 0\n1 s: 4, 2, 0\n"
                                         "1.5 s: 7.75, 0.25, 0\n1.75 s: 8, 0, 0\n2 s: 8, 0, 0"));
        QPushButton& preview = fixture.Find<QPushButton>("sequenceGeneratePreview");
        QPushButton& apply = fixture.Find<QPushButton>("sequenceGenerateApply");
        QLabel& message = fixture.Find<QLabel>("sequenceGeneratorReport");
        QLineEdit& clearance = fixture.Find<QLineEdit>("sequenceGeneratorClearance");
        preview.click();
        authored = fixture.Sampled(cube).Translation;
        mode.setCurrentIndex(3);
        preview.click();
        uniform = fixture.Sampled(cube).Translation;
        mode.setCurrentIndex(2);
        clearance.setText(QStringLiteral("3.75, 4.25, 3"));
        preview.click();
        hasRejected = apply.isEnabled() == false && message.text().contains(QStringLiteral("Control")) == true &&
                      message.text().contains(QStringLiteral("ticks")) == true;
        hasRetained = fixture.Sampled(cube).Translation == uniform;
        clearance.setText(QStringLiteral("3.75, 4.25, 1.8"));
        preview.click();
        report = message.text();
        if (apply.isEnabled() == true)
        {
            apply.click();
        }
        else
        {
            dialogOrNull->close();
        }
    });
    fixture.Trigger("worldSequenceGenerate");
    INFO(report.toStdString());
    CHECK(hasRejected == true);
    CHECK(hasRetained == true);
    CHECK(authored.X == Catch::Approx(0.25));
    CHECK(uniform.X > authored.X);
    CHECK(fixture.Sampled(cube).Translation == authored);
    CheckCaptureSamples(fixture, cube);
    fixture.Seek(QStringLiteral("1 s"));
    CHECK(fixture.Sampled(cube).Translation.Y == Catch::Approx(2));
    for (const uint64 tick :
         {SECOND / 4 - 1, SECOND / 4, SECOND / 4 + 1, 7 * SECOND / 4 - 1, 7 * SECOND / 4, 7 * SECOND / 4 + 1})
    {
        fixture.Seek(QStringLiteral("%1 t").arg(tick));
        const math::Vector3 position = fixture.Sampled(cube).Translation;
        CHECK(position.X >= 0);
        CHECK(position.X <= 8);
        CHECK(position.X == Catch::Approx(tick < SECOND ? 0 : 8).margin(0.00001));
        CHECK(position.Y == Catch::Approx(0).margin(0.00001));
    }
}

TEST_CASE("Camera travel retimes both endpoints and undoes as one edit",
          "[editor][world][sequence-timeline][generator]")
{
    uint64 mapped = 0;
    CHECK(TryRetimeSequenceOffset(1, 3, 2, mapped) == false);
    CHECK(TryRetimeSequenceOffset(SECOND, 2 * SECOND, SECOND, mapped) == true);
    CHECK(mapped == SECOND / 2);
    TimelineFixture fixture;
    const QString cube = fixture.Place(QStringLiteral("Cube"), {});
    fixture.Open(cube);
    fixture.Timeline.CreateSequence();
    fixture.Trigger("worldSequenceAddCamera");
    fixture.Trigger("worldSequenceCameraKey");
    fixture.Seek(QStringLiteral("1 s"));
    fixture.Preview().Orbit(30, 0);
    fixture.Trigger("worldSequenceCameraKey");
    const sequence::SequenceDocument before = fixture.Save();
    const uint64 position = TrackOf(before, sequencer::SequenceChannel::CameraPosition).TrackId;
    const uint64 rotation = TrackOf(before, sequencer::SequenceChannel::CameraRotation).TrackId;
    fixture.SelectRow(SequenceItemKind::Track, QStringLiteral("Camera Position"));
    QToolButton& edit = fixture.Find<QToolButton>("worldSequenceEditMenu");
    Q_EMIT edit.menu()->aboutToShow();
    QString report;
    QTimer::singleShot(0, &fixture.Timeline, [&]() {
        QWidget* dialogOrNull = QApplication::activeModalWidget();
        if (dialogOrNull == nullptr)
        {
            return;
        }
        QComboBox& mode = fixture.Find<QComboBox>("sequenceGeneratorMode");
        mode.setCurrentIndex(2);
        fixture.Find<QLineEdit>("sequenceGeneratorDuration").setText(QStringLiteral("0.5 s"));
        fixture.Find<QPushButton>("sequenceGeneratePreview").click();
        report = fixture.Find<QLabel>("sequenceGeneratorReport").text();
        QPushButton& apply = fixture.Find<QPushButton>("sequenceGenerateApply");
        if (apply.isEnabled() == true)
        {
            apply.click();
        }
        else
        {
            dialogOrNull->close();
        }
    });
    fixture.Trigger("worldSequenceGenerate");
    INFO(report.toStdString());
    const sequence::SequenceDocument after = fixture.Save();
    CHECK(KeyTicks(after, position).last() == SECOND / 2);
    CHECK(KeyTicks(after, rotation) == QList<uint64>{0, SECOND / 2});
    for (const uint64 id : {position, rotation})
    {
        const usize index = sequence::FindSequenceTrack(before, id);
        sequence::SequenceKey source;
        sequence::SequenceKey result;
        REQUIRE(sequence::TryGetSequenceKey(before, index, 1, source) == true);
        REQUIRE(sequence::TryGetSequenceKey(after, index, after.Tracks[index].KeyCount - 1, result) == true);
        CHECK(result.PositionWorld == source.PositionWorld);
        CHECK(result.Rotation == source.Rotation);
    }
    fixture.Trigger("worldSequenceUndoKey");
    const sequence::SequenceDocument restored = fixture.Save();
    CHECK(KeyTicks(restored, position) == KeyTicks(before, position));
    CHECK(KeyTicks(restored, rotation) == KeyTicks(before, rotation));
    fixture.Trigger("worldSequenceRedoKey");
    CheckCaptureSamples(fixture);
}

TEST_CASE("A subject-local camera samples translation and turning and requires explicit regeneration",
          "[editor][world][sequence-timeline][generator]")
{
    TimelineFixture fixture;
    const QString cube = fixture.Place(QStringLiteral("Cube"), {});
    fixture.Open(cube);
    fixture.Timeline.CreateSequence();
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {0, 0, 0});
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("rotation"), {0, 0, 0});
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("position"), {2, 0, 0});
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("rotation"), {0, 90, 0});
    fixture.Seek(QStringLiteral("0 s"));
    fixture.Trigger("worldSequenceAddCamera");
    fixture.Trigger("worldSequenceCameraKey");
    fixture.Seek(QStringLiteral("1 s"));
    fixture.Trigger("worldSequenceCameraKey");
    QComboBox& view = fixture.Find<QComboBox>("worldSequenceCameraView");
    view.setCurrentIndex(1);
    Q_EMIT view.activated(1);
    RenderPreview& preview = fixture.Preview();
    const math::Vector3d before = preview.GetVisibleCameraSample().Pose.Position;
    const auto generate = [&](bool shouldApply) {
        fixture.SelectRow(SequenceItemKind::Track, QStringLiteral("Camera Position"));
        QToolButton& edit = fixture.Find<QToolButton>("worldSequenceEditMenu");
        Q_EMIT edit.menu()->aboutToShow();
        QString report;
        bool isValid = false;
        QTimer::singleShot(0, &fixture.Timeline, [&]() {
            QWidget* dialogOrNull = QApplication::activeModalWidget();
            if (dialogOrNull == nullptr)
            {
                return;
            }
            QComboBox& mode = fixture.Find<QComboBox>("sequenceGeneratorMode");
            mode.setCurrentIndex(mode.count() - 1);
            fixture.Find<QPushButton>("sequenceGeneratePreview").click();
            report = fixture.Find<QLabel>("sequenceGeneratorReport").text();
            QPushButton& apply = fixture.Find<QPushButton>("sequenceGenerateApply");
            isValid = apply.isEnabled();
            if (shouldApply == true && isValid == true)
            {
                apply.click();
            }
            else
            {
                dialogOrNull->close();
            }
        });
        fixture.Trigger("worldSequenceGenerate");
        INFO(report.toStdString());
        REQUIRE(isValid == true);
    };
    generate(false);
    CHECK(preview.GetVisibleCameraSample().Pose.Position == before);
    generate(true);
    const auto error = [&]() {
        const math::Affine3 subject = fixture.Sampled(cube);
        const math::Vector3 expected = subject.Translation + subject.Columns[1] + subject.Columns[2] * 4.0F;
        const math::Vector3d actual = preview.GetVisibleCameraSample().Pose.Position;
        return math::Length(actual - math::Vector3d{static_cast<ludus::foundation::float64>(expected.X),
                                                    static_cast<ludus::foundation::float64>(expected.Y),
                                                    static_cast<ludus::foundation::float64>(expected.Z)});
    };
    CHECK(error() < 0.0001);
    fixture.Seek(QStringLiteral("0 s"));
    CHECK(error() < 0.0001);
    fixture.Seek(QStringLiteral("0.5 s"));
    // The middle of the chord lies 4(1 - cos(45 degrees)) metres inside the arc.
    CHECK(error() == Catch::Approx(1.171572875).margin(0.0001));
    fixture.Seek(QStringLiteral("1 s"));
    CHECK(error() < 0.0001);
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("position"), {3, 0, 0});
    CHECK(error() == Catch::Approx(1).margin(0.0001));
    generate(true);
    CHECK(error() < 0.0001);
    fixture.Trigger("worldSequenceUndoKey");
    CHECK(error() == Catch::Approx(1).margin(0.0001));
    fixture.Trigger("worldSequenceRedoKey");
    CheckCaptureSamples(fixture, cube);
}

TEST_CASE("Visibility keys gate an existing direct light only in the posed scene",
          "[editor][world][sequence-timeline][generator]")
{
    TimelineFixture fixture;
    const QString cube = fixture.Place(QStringLiteral("Cube"), {});
    const QString light = fixture.Place(QStringLiteral("Directional Light"), {});
    fixture.Open(light);
    RenderPreview& preview = fixture.Preview();
    const uint32 count = preview.Scene().AuthoredLights.Count;
    REQUIRE(count > 0);
    fixture.Timeline.CreateSequence();
    QComboBox& channel = fixture.Find<QComboBox>("worldSequenceChannel");
    channel.setCurrentIndex(channel.count() - 1);
    fixture.Find<QPushButton>("worldSequenceKey").click();
    REQUIRE(preview.MakeSequencePreviewScene().AuthoredLights.Count == count - 1);
    fixture.Seek(QStringLiteral("1 s"));
    channel.setCurrentIndex(channel.count() - 2);
    fixture.Find<QPushButton>("worldSequenceKey").click();
    const sequence::SequenceDocument saved = fixture.Save();
    CHECK(TrackOf(saved, sequencer::SequenceChannel::Visibility).KeyCount == 2);
    fixture.OpenClip("clip.luseq.json");
    fixture.Seek(QStringLiteral("0.99 s"));
    CHECK(preview.MakeSequencePreviewScene().AuthoredLights.Count == count - 1);
    fixture.Seek(QStringLiteral("1 s"));
    CHECK(preview.MakeSequencePreviewScene().AuthoredLights.Count == count);
    fixture.Seek(QStringLiteral("0 s"));
    CHECK(preview.Scene().AuthoredLights.Count == count);
    CHECK(fixture.Sampled(cube).Translation == math::Vector3{});
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
TEST_CASE("Proof framing separates size, angle and screen direction", "[editor][world][sequence-timeline][generator]")
{
    const math::Aabb3 box{{-0.5F, -0.25F, -0.5F}, {0.5F, 0.25F, 0.5F}};
    math::Matrix4 projection = math::Matrix4::Identity();
    const SequenceFraming front = MeasureSequenceFraming(box, projection, {0, 0, 2});
    REQUIRE(front.HasBounds == true);
    CHECK(front.Width == Catch::Approx(0.5));
    CHECK(front.Height == Catch::Approx(0.25));
    CHECK(front.CenterX == Catch::Approx(0.5));
    projection.Columns[0].X = 2;
    const SequenceFraming close = MeasureSequenceFraming(box, projection, {0, 0, 2});
    CHECK(close.Width == Catch::Approx(1));
    CHECK(MeasureSequenceViewChange(front, close) == Catch::Approx(0));
    projection = math::Matrix4::Identity();
    projection.Columns[0].X = 0;
    projection.Columns[0].Z = 1;
    projection.Columns[2].X = -1;
    projection.Columns[2].Z = 0;
    const SequenceFraming side = MeasureSequenceFraming(box, projection, {2, 0, 0});
    CHECK(side.Width == front.Width);
    CHECK(MeasureSequenceViewChange(front, side) == Catch::Approx(math::kHalfPiF));
    const math::Vector3 offset{0.25F, 0, 0};
    const math::Aabb3 moved{box.Min + offset, box.Max + offset};
    projection = math::Matrix4::Identity();
    CHECK(CompareSequenceMotion(front, MeasureSequenceFraming(moved, projection, {0, 0, 2})) ==
          SequenceScreenMotion::Right);
    projection.Columns[0].X = -1;
    CHECK(CompareSequenceMotion(front, MeasureSequenceFraming(moved, projection, {0, 0, -2})) ==
          SequenceScreenMotion::Left);
    projection.Columns[3].X = 0.0001F;
    CHECK(CompareSequenceMotion(front, MeasureSequenceFraming(box, projection, {0, 0, -2})) ==
          SequenceScreenMotion::Still);
    projection.Columns[3].W = 0;
    CHECK(MeasureSequenceFraming(box, projection, {0, 0, -2}).HasBounds == false);
}
#endif

namespace
{
constexpr uint64 TAKE_SAMPLE_US = 20000;
constexpr double TAKE_SHAKE_METRES = 0.01;

/// Write a two-second synthetic slide of one metre with 5 Hz shake, lost tracking and two reference marks.
QString WriteCameraTake(const QString& root, double trackingScale = 1)
{
    constexpr int SAMPLES = 101;
    constexpr int LOST_FIRST = 60;
    constexpr int LOST_END = 70;
    constexpr double SHAKE_RADIANS_PER_SAMPLE = 2 * 3.14159265358979 * 5 * 0.02;
    QJsonArray samples;
    for (int index = 0; index < SAMPLES; ++index)
    {
        QJsonObject sample{{"capture_us"_L1, static_cast<qint64>(index * TAKE_SAMPLE_US)}};
        if (index >= LOST_FIRST && index < LOST_END)
        {
            sample.insert("lost"_L1, true);
        }
        else
        {
            sample.insert("origin"_L1, 1);
            sample.insert("position"_L1,
                          QJsonArray{index * 0.01 * trackingScale,
                                     TAKE_SHAKE_METRES * std::sin(SHAKE_RADIANS_PER_SAMPLE * index) * trackingScale,
                                     0});
            sample.insert("rotation"_L1, QJsonArray{0, 0, 0, 1});
        }
        samples.append(sample);
    }
    const auto mark = [](const char* label, int index) {
        return QJsonObject{{"label"_L1, QString::fromLatin1(label)},
                           {"capture_us"_L1, static_cast<qint64>(index * TAKE_SAMPLE_US)},
                           {"position"_L1, QJsonArray{index * 0.01, 0, 0}},
                           {"rotation"_L1, QJsonArray{0, 0, 0, 1}}};
    };
    const QJsonObject identityPose{{"position"_L1, QJsonArray{0, 0, 0}}, {"rotation"_L1, QJsonArray{0, 0, 0, 1}}};
    const QJsonObject take{
        {"format"_L1, "ludus.camera-take"_L1},
        {"version"_L1, 1},
        {"device"_L1,
         QJsonObject{{"name"_L1, "Synthetic tracker"_L1},
                     {"method"_L1, "Analytic slide"_L1},
                     {"synthetic"_L1, true},
                     {"maximum_gap_us"_L1, 100000},
                     {"timing_uncertainty_us"_L1, 0}}},
        {"lens"_L1, QJsonObject{{"policy"_L1, "sequence"_L1}}},
        {"subject"_L1, QJsonArray{0, 0, -5}},
        {"calibrations"_L1, QJsonArray{QJsonObject{{"origin"_L1, 1}, {"lens_to_device"_L1, identityPose}}}},
        {"samples"_L1, samples},
        {"marks"_L1, QJsonArray{mark("Crest", 22), mark("End", SAMPLES - 1)}},
    };
    const QString path = QDir(root).filePath(QStringLiteral("slide.camera-take.json"));
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(QJsonDocument(take).toJson()) > 0);
    return path;
}
} // namespace

TEST_CASE("A handheld take is compared raw and stabilized, then added as one undoable camera",
          "[editor][world][sequence-timeline][camera-take]")
{
    TimelineFixture fixture;
    fixture.Open({});
    fixture.Timeline.CreateSequence();
    fixture.Trigger("worldSequenceAddCamera");
    const QString path = WriteCameraTake(fixture.Root);
    const sequence::SequenceDocument before = fixture.Save();
    const ludus::gameplay::camera::CameraSample view = fixture.Preview().GetVisibleCameraSample();
    const auto shownY = [&fixture]() { return fixture.Preview().GetVisibleCameraSample().Pose.Position.Y; };
    const auto shownX = [&fixture]() { return fixture.Preview().GetVisibleCameraSample().Pose.Position.X; };

    bool hasDialog = false;
    bool isRejectedInPlace = false;
    bool isViewKept = false;
    double rawShake = 0;
    double stabilizedShake = 1;
    double originalShift = 1;
    double soughtShift = 0;
    QString report;
    QString crest;
    QStringList events;
    QTimer::singleShot(0, &fixture.Timeline, [&]() {
        QWidget* dialogOrNull = QApplication::activeModalWidget();
        if (dialogOrNull == nullptr)
        {
            return;
        }
        hasDialog = true;
        QComboBox& shown = fixture.Find<QComboBox>("cameraTakeView");
        QSlider& time = fixture.Find<QSlider>("cameraTakeTime");
        QPushButton& import = fixture.Find<QPushButton>("cameraTakeImport");
        QPushButton& preview = fixture.Find<QPushButton>("cameraTakePreview");
        report = fixture.Find<QLabel>("cameraTakeReport").text();
        QTableWidget& table = fixture.Find<QTableWidget>("cameraTakeEvents");
        for (int row = 0; row < table.rowCount(); ++row)
        {
            events.append(table.item(row, 1)->text());
            crest = table.item(row, 1)->text() == QStringLiteral("Crest")
                        ? table.item(row, 2)->text() + " / "_L1 + table.item(row, 3)->text()
                        : crest;
        }
        // Raw, stabilized and original views of one time, a shake peak at 0.45 s of the two-second slide.
        constexpr int PEAK = 225;
        time.setValue(PEAK);
        stabilizedShake = std::abs(shownY() - view.Pose.Position.Y);
        shown.setCurrentIndex(1);
        rawShake = std::abs(shownY() - view.Pose.Position.Y);
        soughtShift = shownX() - view.Pose.Position.X;
        shown.setCurrentIndex(0);
        originalShift = std::abs(shownX() - view.Pose.Position.X);
        CHECK(import.isEnabled() == false);
        shown.setCurrentIndex(2);

        // A budget the move cannot meet is refused here and keeps the last comparison visible.
        QSpinBox& budget = fixture.Find<QSpinBox>("cameraTakeBudget");
        const int accepted = budget.value();
        const double shiftBefore = shownX();
        budget.setValue(budget.minimum());
        preview.click();
        isRejectedInPlace =
            import.isEnabled() == false && fixture.Find<QLabel>("cameraTakeReport").text().contains("keys"_L1) == true;
        isViewKept = shownX() == shiftBefore;
        budget.setValue(accepted);
        preview.click();
        if (import.isEnabled() == true)
        {
            import.click();
        }
        else
        {
            dialogOrNull->close();
        }
    });
    fixture.Timeline.ImportCameraTake(path);
    INFO(report.toStdString() << '\n' << events.join('\n'_L1).toStdString() << '\n' << crest.toStdString());
    REQUIRE(hasDialog == true);
    CHECK(rawShake > TAKE_SHAKE_METRES * 0.8);
    CHECK(stabilizedShake < TAKE_SHAKE_METRES / 2);
    CHECK(soughtShift == Catch::Approx(0.225).margin(0.01));
    CHECK(originalShift < 1e-6);
    CHECK(isRejectedInPlace == true);
    CHECK(isViewKept == true);
    REQUIRE(events.size() == 3);
    CHECK(events[1].startsWith("Tracking lost"_L1) == true);
    CHECK(crest.contains("mm"_L1) == true);
    CHECK(crest.contains("of frame"_L1) == true);

    const sequence::SequenceDocument imported = fixture.Save();
    REQUIRE(imported.Bindings.GetSize() == before.Bindings.GetSize() + 1);
    CHECK(imported.Bindings[0].BindingId == before.Bindings[0].BindingId);
    CHECK(imported.Bindings[0].Camera == before.Bindings[0].Camera);
    CHECK(TrackOf(imported, sequencer::SequenceChannel::CameraPosition).KeyCount > 2);
    fixture.Trigger("worldSequenceUndoKey");
    CHECK(fixture.Save().Bindings.GetSize() == before.Bindings.GetSize());
}

TEST_CASE("A scaled take offers the scale its marks measure, and a cancelled or broken take changes nothing",
          "[editor][world][sequence-timeline][camera-take]")
{
    TimelineFixture fixture;
    fixture.Open({});
    fixture.Timeline.CreateSequence();
    fixture.Trigger("worldSequenceAddCamera");
    fixture.Save();
    const QString clip = QDir(fixture.Root).filePath(QStringLiteral("clip.luseq.json"));
    const QByteArray before = TimelineFixture::ReadBytes(clip);
    const QString path = WriteCameraTake(fixture.Root, 0.8);
    double fitted = 0;
    QTimer::singleShot(0, &fixture.Timeline, [&]() {
        QWidget* dialogOrNull = QApplication::activeModalWidget();
        if (dialogOrNull != nullptr)
        {
            fixture.Find<QPushButton>("cameraTakeFitScale").click();
            fitted = fixture.Find<QDoubleSpinBox>("cameraTakeScale").value();
            dialogOrNull->close();
        }
    });
    fixture.Timeline.ImportCameraTake(path);
    CHECK(fitted == Catch::Approx(1.25).margin(0.02));
    fixture.Save();
    CHECK(TimelineFixture::ReadBytes(clip) == before);

    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write("{\"format\": \"ludus.camera-take\", \"version\": 9}") > 0);
    file.close();
    fixture.Timeline.ImportCameraTake(path);
    CHECK(fixture.ProblemText().contains("not imported"_L1) == true);
    fixture.Save();
    CHECK(TimelineFixture::ReadBytes(clip) == before);
}

TEST_CASE("The handheld fixture replays in the viewport and is packaged as the same camera clip",
          "[editor][world][sequence-timeline][camera-take][gpu]")
{
    constexpr int WIDTH = 640;
    // The toolbar takes 38 pixels, so the picture is 640 by 360 like the packaged one.
    constexpr int HEIGHT = 398;
    constexpr int TIMEOUT_MILLISECONDS = 120'000;
    // Set LUDUS_EDITOR_CAMERA_TAKE_CAPTURE to keep the images and the prepared snapshot.
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_CAMERA_TAKE_CAPTURE");
    const ludus::editor::tests::ScopedViewportMode mode(QByteArrayLiteral("offscreen"));
    ludus::graphics::rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            ludus::graphics::rhi::Shutdown();
        }
    } guard;
    TimelineFixture fixture(true);
    const QDir repository(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT));
    QJsonObject room = QJsonDocument::fromJson(TimelineFixture::ReadBytes(repository.filePath(
                                                   "examples/locked-door-room/worlds/locked-door.world.json"_L1)))
                           .object();
    QJsonArray entities = room.value("entities"_L1).toArray();
    for (QJsonValueRef value : entities)
    {
        QJsonObject entity = value.toObject();
        QJsonObject components = entity.value("components"_L1).toObject();
        if (components.contains("interactBehavior"_L1) == true)
        {
            // The door panel starts the handheld shot instead of opening the door.
            components.remove("interactBehavior"_L1);
            components.insert("interactSequence"_L1, QJsonObject{{"clip"_L1, "clip.luseq.json"_L1}, {"reach"_L1, 2}});
            entity.insert("components"_L1, components);
            value = entity;
        }
    }
    room.insert("entities"_L1, entities);
    QString error;
    const bool isLoaded = fixture.World.Load(QJsonDocument(room).toJson(), error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    fixture.Open({});

    PreviewViewport& viewport = fixture.Viewport();
    RenderPreview& preview = fixture.Preview();
    viewport.resize(WIDTH, HEIGHT);
    viewport.show();
    preview.SetShading(PreviewShading::Lit);
    REQUIRE(preview.Start() == true);
    static_cast<void>(QTest::qWaitFor([&]() { return viewport.PresentedFrames() >= 2 || preview.Running() == false; },
                                      TIMEOUT_MILLISECONDS));
    const bool hasImages = preview.HasDevice() == true && viewport.PresentedFrames() >= 2;
    QWidget* canvasOrNull = viewport.findChild<QWidget*>(QStringLiteral("LudusOffscreenViewport"));
    const auto save = [&](QWidget* widget, const QString& name) {
        if (capture.isEmpty() == false)
        {
            CHECK(widget->grab().save(QDir(capture).filePath(name + ".png"_L1)) == true);
        }
    };
    const auto saveViewport = [&](const QString& name) {
        if (hasImages == true && canvasOrNull != nullptr)
        {
            CHECK(QTest::qWaitFor(
                      [&]() {
                          return viewport.GetPresentedWorldLightingFrame().SequenceRevision ==
                                 preview.GetSequencePreviewRevision();
                      },
                      TIMEOUT_MILLISECONDS) == true);
            save(canvasOrNull, name);
        }
    };

    fixture.Timeline.CreateSequence();
    bool isImported = false;
    QString report;
    QTimer::singleShot(0, &fixture.Timeline, [&]() {
        QWidget* dialogOrNull = QApplication::activeModalWidget();
        if (dialogOrNull == nullptr)
        {
            return;
        }
        // The tracker measured 1.5 % short. Its marks recover the scale.
        fixture.Find<QPushButton>("cameraTakeFitScale").click();
        CHECK(fixture.Find<QDoubleSpinBox>("cameraTakeScale").value() == Catch::Approx(1 / 0.985).margin(0.002));
        fixture.Find<QPushButton>("cameraTakePreview").click();
        // Mark D, 2.4 s into the six-second take, has the largest shake of the eight marks.
        constexpr int MARK_D = 400;
        fixture.Find<QSlider>("cameraTakeTime").setValue(MARK_D);
        QComboBox& shown = fixture.Find<QComboBox>("cameraTakeView");
        shown.setCurrentIndex(1);
        saveViewport(QStringLiteral("raw"));
        shown.setCurrentIndex(2);
        saveViewport(QStringLiteral("stabilized"));
        report = fixture.Find<QLabel>("cameraTakeReport").text();
        save(dialogOrNull, QStringLiteral("dialog"));
        if (capture.isEmpty() == false)
        {
            // The path each view actually shows, for the documentation's chart.
            QFile path(QDir(capture).filePath("path.csv"_L1));
            REQUIRE(path.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
            for (const int view : {1, 2})
            {
                shown.setCurrentIndex(view);
                for (int step = 0; step <= fixture.Find<QSlider>("cameraTakeTime").maximum(); ++step)
                {
                    fixture.Find<QSlider>("cameraTakeTime").setValue(step);
                    const math::Vector3d position = preview.GetVisibleCameraSample().Pose.Position;
                    path.write(QStringLiteral("%1,%2,%3,%4,%5\n")
                                   .arg(view)
                                   .arg(step)
                                   .arg(position.X, 0, 'f', 6)
                                   .arg(position.Y, 0, 'f', 6)
                                   .arg(position.Z, 0, 'f', 6)
                                   .toUtf8());
                }
            }
        }
        QPushButton& import = fixture.Find<QPushButton>("cameraTakeImport");
        isImported = import.isEnabled();
        isImported == true ? import.click() : static_cast<void>(dialogOrNull->close());
    });
    fixture.Timeline.ImportCameraTake(
        repository.filePath("tests/fixtures/camera_take/handheld-dolly.camera-take.json"_L1));
    INFO(report.toStdString() << fixture.ProblemText().toStdString());
    REQUIRE(isImported == true);
    const sequence::SequenceDocument saved = fixture.Save();
    REQUIRE(saved.Bindings.GetSize() == 1);
    // The viewport keeps looking through the imported camera, back at the playhead.
    const math::Vector3d start = preview.GetVisibleCameraSample().Pose.Position;
    CHECK(start.X == Catch::Approx(-1.1));
    CHECK(start.Y == Catch::Approx(1.5));
    CHECK(start.Z == Catch::Approx(0.7));

    // Play receives the saved camera keys alone: no take, tracker or animated object.
    const QString output = QDir(fixture.Root).filePath(QStringLiteral("room.luplay"));
    const bool isPrepared = PrepareSavedPlayableWorld(fixture.Root, "room.world.json"_L1, "raster"_L1, output, error);
    INFO(error.toStdString());
    REQUIRE(isPrepared == true);
    const QByteArray bytes = TimelineFixture::ReadBytes(output);
    ludus::first_person::PlayableSnapshot snapshot;
    REQUIRE(
        ludus::first_person::DecodePlayableSnapshot(
            {reinterpret_cast<const ludus::foundation::uint8*>(bytes.constData()), static_cast<usize>(bytes.size())},
            snapshot) == true);
    REQUIRE(snapshot.Sequences.GetSize() == 1);
    CHECK(snapshot.Sequences[0].Objects.IsEmpty() == true);
    // The panel is a built-in cube. Interact reaches it at its own transform.
    CHECK(snapshot.Sequences[0].PivotToWorld.Translation.X == Catch::Approx(1.2));
    CHECK(snapshot.Sequences[0].PivotToWorld.Translation.Z == Catch::Approx(-4.8));
    ludus::content::Bytes cooked;
    sequence::SequenceContentError problem;
    REQUIRE(sequence::TryCookSequence(saved, cooked, problem) == sequence::SequenceContentStatus::Success);
    const QByteArray savedClip(reinterpret_cast<const char*>(cooked.Data().data()),
                               static_cast<qsizetype>(cooked.Data().size()));
    const QByteArray playedClip(reinterpret_cast<const char*>(snapshot.Sequences[0].Clip.GetData()),
                                static_cast<qsizetype>(snapshot.Sequences[0].Clip.GetSize()));
    const bool isSameClip = savedClip == playedClip;
    CHECK(isSameClip == true);
    if (capture.isEmpty() == false)
    {
        QFile::remove(QDir(capture).filePath("room.luplay"_L1));
        CHECK(QFile::copy(output, QDir(capture).filePath("room.luplay"_L1)) == true);
    }
    for (const QString& seconds : {QStringLiteral("0"),
                                   QStringLiteral("1.6"),
                                   QStringLiteral("3.2"),
                                   QStringLiteral("4"),
                                   QStringLiteral("5.2")})
    {
        fixture.Seek(seconds + " s"_L1);
        saveViewport(QStringLiteral("editor-") + seconds);
    }
    fixture.CheckWorldUnchanged();
    if (hasImages == false)
    {
        SKIP("[capability-unavailable:portable-raster] No Vulkan device (install lavapipe for the viewport images)");
    }
}

TEST_CASE("Two objects and a camera animate together while one track is edited, muted and undone",
          "[editor][world][sequence-timeline]")
{
    // Independent object motions on one timeline follow Hackathorn, Anima II: A 3-D Color Animation System
    // (SIGGRAPH '77, section 3.3), which issue #1189 adapts to typed tracks and explicit writers.
    TimelineFixture fixture;
    const QString left = fixture.Place(QStringLiteral("Cube"), {{"x"_L1, -2}}, QStringLiteral("Lift"));
    const QString right = fixture.Place(QStringLiteral("Cube"), {{"x"_L1, 2}}, QStringLiteral("Lift door"));
    fixture.Open(left);
    fixture.Timeline.CreateSequence();
    REQUIRE(fixture.Timeline.IsPreviewing() == true);
    fixture.Trigger("worldSequenceAddCamera");
    fixture.Trigger("worldSequenceCameraKey");
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {-2, 0, 0});
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("position"), {-2, 4, 0});
    fixture.Select(right);
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {2, 0, 0});
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("position"), {2, 0, 6});
    fixture.Seek(QStringLiteral("0.5 s"));
    const math::Affine3 leftHalf = fixture.Sampled(left);
    const math::Affine3 rightHalf = fixture.Sampled(right);
    CHECK(leftHalf.Translation.Y == Catch::Approx(2));
    CHECK(rightHalf.Translation.Z == Catch::Approx(3));

    // Mute one track: only its object returns to the authored pose.
    QTreeWidgetItem& track = fixture.Row(SequenceItemKind::Track, QStringLiteral("Position"), QStringLiteral("Lift"));
    track.setCheckState(0, Qt::Unchecked);
    REQUIRE(QTest::qWaitFor([&]() { return fixture.Sampled(left).Translation.Y == 0; }) == true);
    CHECK(fixture.Sampled(right) == rightHalf);
    fixture.Trigger("worldSequenceUndoKey");
    CHECK(fixture.Sampled(left) == leftHalf);

    // Edit one value: the other object and the camera keep their exact samples.
    fixture.SelectRow(SequenceItemKind::Track, QStringLiteral("Position"), QStringLiteral("Lift"));
    fixture.Trigger("worldSequenceNextKey");
    QLineEdit& value = fixture.Find<QLineEdit>("worldSequenceKeyValue");
    CHECK(value.text() == QStringLiteral("-2, 4, 0 m"));
    value.setText(QStringLiteral("-2, 8, 0"));
    QTest::keyClick(&value, Qt::Key_Return);
    fixture.Seek(QStringLiteral("0.5 s"));
    CHECK(fixture.Sampled(left).Translation.Y == Catch::Approx(4));
    CHECK(fixture.Sampled(right) == rightHalf);

    // A second enabled writer is refused by name, and the accepted sample stays on screen.
    fixture.SelectRow(SequenceItemKind::Track, QStringLiteral("Position"), QStringLiteral("Lift"));
    fixture.Trigger("worldSequenceDuplicate");
    const math::Affine3 accepted = fixture.Sampled(left);
    const uint64 revision = fixture.Preview().GetSequencePreviewRevision();
    fixture.Trigger("worldSequenceMute");
    CHECK(fixture.ProblemText().contains(fixture.World.GetQualifiedEntityName(left) +
                                         QStringLiteral(" Position and ")) == true);
    CHECK(fixture.ProblemText().contains(fixture.World.GetQualifiedEntityName(left) +
                                         QStringLiteral(" Position · Take 2")) == true);
    CHECK(fixture.Sampled(left) == accepted);
    CHECK(fixture.Preview().GetSequencePreviewRevision() == revision);
    fixture.Find<QPushButton>("worldSequenceRepair").click();
    CHECK(fixture.ProblemText().isEmpty() == true);
    CHECK(fixture.Sampled(left) == accepted);

    const sequence::SequenceDocument saved = fixture.Save();
    REQUIRE(saved.Bindings.GetSize() == 3);
    CHECK(saved.CameraSelection.GetSize() == 1);
    fixture.Timeline.StopPreview();
    fixture.OpenClip("clip.luseq.json");
    fixture.Seek(QStringLiteral("0.5 s"));
    CHECK(fixture.Sampled(left) == accepted);
    CHECK(fixture.Sampled(right) == rightHalf);
    fixture.CheckWorldUnchanged();
}

TEST_CASE("Shifting one channel keeps every other key, and seeking equals playing",
          "[editor][world][sequence-timeline]")
{
    TimelineFixture fixture;
    const QString cube = fixture.Place(QStringLiteral("Cube"), {});
    fixture.Open(cube);
    fixture.Timeline.CreateSequence();
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {0, 0, 0});
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("position"), {4, 0, 0});
    fixture.PoseKey(QStringLiteral("0.5 s"), QStringLiteral("rotation"), {0, 0, 0});
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("rotation"), {0, 60, 0});
    const sequence::SequenceDocument before = fixture.Save();
    const uint64 position = TrackOf(before, sequencer::SequenceChannel::Translation).TrackId;
    const uint64 rotation = TrackOf(before, sequencer::SequenceChannel::Rotation).TrackId;

    fixture.SelectRow(SequenceItemKind::Track, QStringLiteral("Rotation"));
    AnswerPrompt(fixture.Timeline, QStringLiteral("0.25 s"), true);
    fixture.Trigger("worldSequenceShiftTrack");
    const sequence::SequenceDocument shifted = fixture.Save();
    CHECK(KeyTicks(shifted, rotation) == QList<uint64>{SECOND * 3 / 4, SECOND * 5 / 4});
    CHECK(KeyTicks(shifted, position) == KeyTicks(before, position));

    // A shift that would pass zero keeps the document and offers another try.
    AnswerPrompt(fixture.Timeline, QStringLiteral("-2 s"), true);
    fixture.Trigger("worldSequenceShiftTrack");
    CHECK(fixture.ProblemText().isEmpty() == false);
    CHECK(fixture.Find<QPushButton>("worldSequenceRepair").isHidden() == false);
    CHECK(KeyTicks(fixture.Save(), rotation) == KeyTicks(shifted, rotation));

    // Playback samples from the clock, so the same instant reached by seeking is identical.
    fixture.Seek(QStringLiteral("0 s"));
    fixture.Trigger("worldSequencePlay");
    REQUIRE(fixture.Timeline.IsPlaying() == true);
    constexpr uint64 STARTED = 1'000;
    constexpr uint64 HALF_SECOND = 500'000'000;
    fixture.Timeline.AdvancePlayback(STARTED);
    fixture.Timeline.AdvancePlayback(STARTED + HALF_SECOND);
    fixture.Timeline.AdvancePlayback(STARTED + 2 * HALF_SECOND);
    CHECK(fixture.Timeline.GetPlayheadTick() == SECOND);
    const math::Affine3 played = fixture.Sampled(cube);
    fixture.Seek(QStringLiteral("0.5 s"));
    CHECK(fixture.Timeline.IsPlaying() == false);
    fixture.Seek(QStringLiteral("1 s"));
    CHECK(fixture.Sampled(cube) == played);

    fixture.Trigger("worldSequenceUndoKey");
    CHECK(KeyTicks(fixture.Save(), rotation) == KeyTicks(before, rotation));
    fixture.CheckWorldUnchanged();
}

TEST_CASE("The timeline outline navigates and edits exact keys from the keyboard and keeps rejected drafts",
          "[editor][world][sequence-timeline]")
{
    // A navigable textual outline synchronized with the playhead follows Huh et al., AVscript (CHI 2023, sections
    // 4.2.2-4.2.3), which issue #1189 adapts to authored bindings and keys.
    TimelineFixture fixture;
    const QString lamp = fixture.Place(QStringLiteral("Cube"), {}, QStringLiteral("Lamp"));
    const QString twin = fixture.Place(QStringLiteral("Cube"), {{"x"_L1, 5}}, QStringLiteral("Lamp"));
    fixture.Open(lamp);
    fixture.Timeline.CreateSequence();
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {0, 0, 0});
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("position"), {0, 2, 0});
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("rotation"), {0, 0, 0});
    fixture.Select(twin);
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {5, 0, 0});
    QTreeWidget& outline = fixture.Find<QTreeWidget>("worldSequenceOutline");
    REQUIRE(outline.topLevelItemCount() == 2);
    // Equal names stay distinguishable in the text itself.
    CHECK(outline.topLevelItem(0)->text(0) != outline.topLevelItem(1)->text(0));

    QTreeWidgetItem* positionOrNull = outline.topLevelItem(0)->child(0);
    REQUIRE(positionOrNull->text(0) == QStringLiteral("Position"));
    outline.setCurrentItem(positionOrNull);
    QTest::keyClick(&outline, Qt::Key_Right);
    QTest::keyClick(&outline, Qt::Key_Down);
    QTest::keyClick(&outline, Qt::Key_Down);
    REQUIRE(outline.currentItem() != nullptr);
    CHECK(outline.currentItem()->text(1) == QStringLiteral("1 s"));
    CHECK(outline.currentItem()->text(2) == QStringLiteral("0, 2, 0 m"));
    CHECK(outline.currentItem()->text(3) == QStringLiteral("Linear"));
    CHECK(fixture.Timeline.GetPlayheadTick() == SECOND);

    // A duplicate time keeps the typed draft and names the collision beside it.
    QLineEdit& time = fixture.Find<QLineEdit>("worldSequenceKeyTime");
    QTest::keyClick(&outline, Qt::Key_Return);
    time.setText(QStringLiteral("0 s"));
    const sequence::SequenceDocument before = fixture.Save();
    const uint64 track = TrackOf(before, sequencer::SequenceChannel::Translation).TrackId;
    QTest::keyClick(&time, Qt::Key_Return);
    CHECK(time.text() == QStringLiteral("0 s"));
    CHECK(fixture.ProblemText().contains(QStringLiteral("already has a key at 0 s")) == true);
    CHECK(KeyTicks(fixture.Save(), track) == KeyTicks(before, track));
    // The same field, corrected, applies through the same operation as a drag.
    time.setText(QStringLiteral("1.5"));
    QTest::keyClick(&time, Qt::Key_Return);
    CHECK(fixture.ProblemText().isEmpty() == true);
    CHECK(KeyTicks(fixture.Save(), track) == QList<uint64>{0, SECOND * 3 / 2});
    CHECK(fixture.View().GetSelection() ==
          SequenceItem{ .Kind = SequenceItemKind::Key, .Id = track, .Tick = SECOND * 3 / 2 });

    // Reordering rows keeps the exact key selected.
    const SequenceItem selected = fixture.View().GetSelection();
    QTest::keyClick(&outline, Qt::Key_Down, Qt::AltModifier);
    CHECK(outline.topLevelItem(0)->child(0)->text(0) == QStringLiteral("Rotation"));
    CHECK(fixture.View().GetSelection() == selected);
    CHECK(outline.currentItem()->text(1) == QStringLiteral("1.5 s"));
    QTest::keyClick(&outline, Qt::Key_Z, Qt::ControlModifier);
    CHECK(outline.topLevelItem(0)->child(0)->text(0) == QStringLiteral("Position"));

    // The repairs apply what they name.
    time.setText(QStringLiteral("0 s"));
    QTest::keyClick(&time, Qt::Key_Return);
    QPushButton& replace = fixture.Find<QPushButton>("worldSequenceAlternativeRepair");
    CHECK(replace.text() == QStringLiteral("Replace That Key"));
    // Replacing discards a key, so it names that key first and Cancel is the default.
    AnswerConfirmation(fixture.Timeline, QStringLiteral("key at 0 s"), false);
    replace.click();
    CHECK(KeyTicks(fixture.Save(), track) == QList<uint64>{0, SECOND * 3 / 2});
    CHECK(fixture.ProblemText().contains(QStringLiteral("already has a key at 0 s")) == true);
    AnswerConfirmation(fixture.Timeline, QStringLiteral("key at 0 s"), true);
    replace.click();
    CHECK(KeyTicks(fixture.Save(), track) == QList<uint64>{0});
    fixture.CheckWorldUnchanged();
}

TEST_CASE("A scaled moving parent carries a rotating child's shear and an untracked sibling",
          "[editor][world][sequence-timeline]")
{
    TimelineFixture fixture;
    const QString child = fixture.Place(QStringLiteral("Cube"), {{"x"_L1, 1}, {"sy"_L1, 2}}, QStringLiteral("Child"));
    const QString sibling = fixture.Place(QStringLiteral("Cube"), {{"y"_L1, 1}, {"rz"_L1, 30}});
    const QString parent = fixture.Place(QStringLiteral("Hinge"), {});
    QString error;
    REQUIRE(fixture.World.SetTransformParent({child, sibling}, parent, error) == true);
    fixture.Open(parent);
    fixture.Timeline.CreateSequence();
    const math::Affine3 siblingRest = fixture.Sampled(sibling);
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {0, 0, 0});
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("position"), {0, 0, 4});
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("scale"), {1, 1, 1});
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("scale"), {3, 1, 1});
    fixture.Select(child);
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("rotation"), {0, 0, 0});
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("rotation"), {0, 0, 45});

    const math::Affine3 parentToWorld{ .Columns = {{3, 0, 0}, {0, 1, 0}, {0, 0, 1}}, .Translation = {0, 0, 4} };
    const math::TransformTRS childToParent
    {
        .Translation = {1, 0, 0},
        .Rotation = WorldDocument::MakeScenePlacementRotation({0, 0, 45}),
        .Scale = {1, 2, 1},
    };
    const math::Affine3 childToWorld = math::Compose(parentToWorld, math::ToAffine3(childToParent));
    CheckNear(fixture.Sampled(child), childToWorld);
    // The composed axes are no longer perpendicular; a decomposed transform would have lost that.
    CHECK(math::Abs(math::Dot(fixture.Sampled(child).Columns[0], fixture.Sampled(child).Columns[1])) > 1);
    const math::Affine3 siblingPosed = fixture.Sampled(sibling);
    CheckNear(siblingPosed, math::Compose(parentToWorld, siblingRest));

    // Editing only the child leaves the parent and sibling exactly where they were.
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("rotation"), {0, 0, 20});
    CHECK(fixture.Sampled(sibling) == siblingPosed);
    fixture.CheckWorldUnchanged();
}

TEST_CASE("A world position keys the parent-local value at the playhead and can be cancelled or undone",
          "[editor][world][sequence-timeline]")
{
    TimelineFixture fixture;
    const QString child = fixture.Place(QStringLiteral("Cube"), {{"x"_L1, 1}}, QStringLiteral("Child"));
    const QString parent = fixture.Place(QStringLiteral("Hinge"), {});
    QString error;
    REQUIRE(fixture.World.SetTransformParent({child}, parent, error) == true);
    fixture.Open(parent);
    fixture.Timeline.CreateSequence();
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("rotation"), {0, 0, 0});
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("rotation"), {0, 0, 90});
    fixture.Select(child);
    fixture.Seek(QStringLiteral("1 s"));
    CHECK(fixture.Sampled(child).Translation.Y == Catch::Approx(1));
    const usize trackCount = fixture.Save().Tracks.GetSize();

    AnswerPrompt(fixture.Timeline, QStringLiteral("5, 5, 5"), false);
    fixture.Trigger("worldSequenceWorldPosition");
    CHECK(fixture.Save().Tracks.GetSize() == trackCount);

    AnswerPrompt(fixture.Timeline, QStringLiteral("0, 3, 2"), true);
    fixture.Trigger("worldSequenceWorldPosition");
    const math::Vector3 keyed = fixture.Sampled(child).Translation;
    CHECK(math::Length(keyed - math::Vector3{0, 3, 2}) < 1e-4F);
    const sequence::SequenceDocument saved = fixture.Save();
    sequence::SequenceKey key;
    const uint64 track = TrackOf(saved, sequencer::SequenceChannel::Translation).TrackId;
    REQUIRE(sequence::TryGetSequenceKey(saved, sequence::FindSequenceTrack(saved, track), 0, key) == true);
    CHECK(key.Tick == SECOND);
    CHECK(math::Length(key.Vector - math::Vector3{3, 0, 2}) < 1e-4F);
    fixture.Trigger("worldSequenceUndoKey");
    CHECK(fixture.Save().Tracks.GetSize() == trackCount);

    // A gizmo drag under the moving parent works in the parent's frame at this time, even while an older image shows.
    ViewportObjectInteraction& interaction = fixture.Interaction();
    interaction.SetTool(ViewportObjectInteraction::Tool::Move);
    fixture.Pose(QStringLiteral("position"), {2, 0, 0});
    CHECK(fixture.Sampled(child).Translation.Y == Catch::Approx(2));
    fixture.Seek(QStringLiteral("0.5 s"));
    CHECK(fixture.Interaction().GetCurrentPlacement().value("position"_L1) == QJsonArray{1, 0, 0});
    fixture.CheckWorldUnchanged();
}

TEST_CASE("Requested and presented sample times stay separate while images lag", "[editor][world][sequence-timeline]")
{
    TimelineFixture fixture;
    const QString cube = fixture.Place(QStringLiteral("Cube"), {});
    fixture.Open(cube);
    fixture.Timeline.CreateSequence();
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {0, 0, 0});
    fixture.PoseKey(QStringLiteral("0.5 s"), QStringLiteral("position"), {1, 0, 0});
    fixture.PoseKey(QStringLiteral("1.5 s"), QStringLiteral("position"), {9, 0, 0});
    const QLabel& presentation = fixture.Find<QLabel>("worldSequencePresentation");
    CHECK(presentation.text().contains(QStringLiteral("not drawn yet")) == true);

    fixture.Seek(QStringLiteral("0.25 s"));
    const uint64 slow = fixture.Preview().GetSequencePreviewRevision();
    fixture.Seek(QStringLiteral("1 s"));
    const uint64 current = fixture.Preview().GetSequencePreviewRevision();
    REQUIRE(current > slow);
    fixture.Timeline.RecordPresentedRevision(slow);
    CHECK(presentation.text().contains(QStringLiteral("showing 0.25 s (between keys at 0 s and 0.5 s)")) == true);
    CHECK(presentation.text().contains(QStringLiteral("requested 1 s (between keys at 0.5 s and 1.5 s)")) == true);
    fixture.Timeline.RecordPresentedRevision(current);
    CHECK(presentation.text().contains(QStringLiteral("showing 1 s")) == true);
    CHECK(presentation.text().contains(QStringLiteral("requested")) == false);
    // A late completion of the older sample changes neither the report nor the pose.
    fixture.Timeline.RecordPresentedRevision(slow);
    CHECK(presentation.text().contains(QStringLiteral("showing 1 s")) == true);
    CHECK(fixture.Sampled(cube).Translation.X == Catch::Approx(5));

    // Slow presentation skips samples; the preview clock still decides the next one.
    fixture.Trigger("worldSequencePlay");
    constexpr uint64 QUARTER_SECOND = 250'000'000;
    fixture.Timeline.AdvancePlayback(0);
    fixture.Timeline.AdvancePlayback(QUARTER_SECOND);
    CHECK(fixture.Timeline.GetPlayheadTick() == SECOND * 5 / 4);
    CHECK(presentation.text().contains(QStringLiteral("showing 1 s")) == true);
    CHECK(presentation.text().contains(QStringLiteral("requested 1.25 s")) == true);
}

TEST_CASE("Dragging a key snaps, cancels on Escape and keeps its identity across zoom and collapse",
          "[editor][world][sequence-timeline]")
{
    TimelineFixture fixture;
    const QString cube = fixture.Place(QStringLiteral("Cube"), {});
    fixture.Open(cube);
    fixture.Timeline.CreateSequence();
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {0, 0, 0});
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("position"), {1, 0, 0});
    fixture.PoseKey(QStringLiteral("0.5 s"), QStringLiteral("rotation"), {0, 10, 0});
    fixture.Timeline.resize(1100, 420);
    fixture.Timeline.show();
    QApplication::processEvents();
    const sequence::SequenceDocument before = fixture.Save();
    const uint64 track = TrackOf(before, sequencer::SequenceChannel::Translation).TrackId;
    QWidget& canvas = fixture.Find<QWidget>("worldSequenceCanvas");
    SequenceTimelineView& view = fixture.View();
    QPoint start;
    QPoint end;
    REQUIRE(view.TryGetKeyPosition(track, 0, start) == true);
    REQUIRE(view.TryGetKeyPosition(track, SECOND, end) == true);
    REQUIRE(end.x() > start.x());
    const QPoint half((start.x() + end.x()) / 2, end.y());

    const auto drag = [&](QPoint destination) {
        QPoint position;
        REQUIRE(view.TryGetKeyPosition(track, SECOND, position) == true);
        QTest::mousePress(&canvas, Qt::LeftButton, {}, position);
        QMouseEvent move(QEvent::MouseMove,
                         QPointF(destination),
                         canvas.mapToGlobal(QPointF(destination)),
                         Qt::LeftButton,
                         Qt::LeftButton,
                         {});
        QApplication::sendEvent(&canvas, &move);
        REQUIRE(view.IsDraggingKey() == true);
    };
    drag(half);
    QTest::keyClick(&canvas, Qt::Key_Escape);
    CHECK(view.IsDraggingKey() == false);
    QTest::mouseRelease(&canvas, Qt::LeftButton, {}, half);
    CHECK(KeyTicks(fixture.Save(), track) == QList<uint64>{0, SECOND});

    drag(half);
    QTest::mouseRelease(&canvas, Qt::LeftButton, {}, half);
    const QList<uint64> moved = KeyTicks(fixture.Save(), track);
    REQUIRE(moved.size() == 2);
    CHECK(moved[1] % (SECOND / 60) == 0);
    CHECK(moved[1] < SECOND);
    CHECK(moved[1] > 0);
    fixture.Trigger("worldSequenceUndoKey");
    CHECK(KeyTicks(fixture.Save(), track) == QList<uint64>{0, SECOND});

    // The press that starts a drag also restarts a stopped preview, which must not drop the drag.
    fixture.Timeline.StopPreview();
    drag(half);
    QTest::mouseRelease(&canvas, Qt::LeftButton, {}, half);
    CHECK(fixture.Timeline.IsPreviewing() == true);
    CHECK(KeyTicks(fixture.Save(), track) == moved);
    fixture.Trigger("worldSequenceUndoKey");

    // Dropping on another key keeps both and explains why.
    drag(start);
    QTest::mouseRelease(&canvas, Qt::LeftButton, {}, start);
    CHECK(fixture.ProblemText().contains(QStringLiteral("already has a key")) == true);
    CHECK(KeyTicks(fixture.Save(), track) == QList<uint64>{0, SECOND});

    // Align the rotation key with an exact key of another track, and meet a collision there.
    const SequenceItem selected = view.GetSelection();
    CHECK(selected == SequenceItem{ .Kind = SequenceItemKind::Key, .Id = track, .Tick = SECOND });
    QTreeWidget& outline = fixture.Find<QTreeWidget>("worldSequenceOutline");
    outline.collapseAll();
    fixture.Trigger("worldSequenceZoomIn");
    fixture.Trigger("worldSequenceZoomIn");
    CHECK(view.GetSelection() == selected);
    CHECK(canvas.grab().isNull() == false);
    fixture.Trigger("worldSequenceZoomRange");
    QPoint collapsed;
    REQUIRE(view.TryGetKeyPosition(track, SECOND, collapsed) == true);
    CHECK(collapsed.y() < end.y());
    fixture.CheckWorldUnchanged();

    // With every track muted, the sequence shows the authored World and reports no problem.
    const math::Affine3 authored{ .Columns = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, .Translation = {0, 0, 0} };
    fixture.Seek(QStringLiteral("0.75 s"));
    for (const QString& name : {QStringLiteral("Position"), QStringLiteral("Rotation")})
    {
        fixture.SelectRow(SequenceItemKind::Track, name);
        fixture.Trigger("worldSequenceMute");
    }
    CHECK(fixture.ProblemText().isEmpty() == true);
    CheckNear(fixture.Sampled(cube), authored);
}

TEST_CASE("A key aligns to an exact key on another track", "[editor][world][sequence-timeline]")
{
    TimelineFixture fixture;
    const QString cube = fixture.Place(QStringLiteral("Cube"), {});
    fixture.Open(cube);
    fixture.Timeline.CreateSequence();
    fixture.PoseKey(QStringLiteral("0.5 s"), QStringLiteral("position"), {0, 0, 0});
    fixture.PoseKey(QStringLiteral("705600001 t"), QStringLiteral("rotation"), {0, 10, 0});
    const uint64 track = TrackOf(fixture.Save(), sequencer::SequenceChannel::Translation).TrackId;
    fixture.SelectRow(SequenceItemKind::Track, QStringLiteral("Position"));
    fixture.Trigger("worldSequencePreviousKey");
    QToolButton& edit = fixture.Find<QToolButton>("worldSequenceEditMenu");
    const auto align = [&]() {
        Q_EMIT edit.menu()->aboutToShow();
        for (QAction* action : edit.menu()->findChildren<QAction*>())
        {
            if (action->text() == QStringLiteral("Key 1 · ≈1 s"))
            {
                action->trigger();
                return;
            }
        }
        FAIL("The rotation key is not offered");
    };
    align();
    CHECK(KeyTicks(fixture.Save(), track) == QList<uint64>{SECOND + 1});
    fixture.Trigger("worldSequenceUndoKey");
    fixture.PoseKey(QStringLiteral("705600001 t"), QStringLiteral("position"), {1, 0, 0});
    fixture.SelectRow(SequenceItemKind::Track, QStringLiteral("Position"));
    fixture.Trigger("worldSequencePreviousKey");
    align();
    CHECK(fixture.ProblemText().contains(QStringLiteral("already has a key")) == true);
    CHECK(KeyTicks(fixture.Save(), track) == QList<uint64>{SECOND / 2, SECOND + 1});
}

TEST_CASE("Loop wrap, exclusive end and visibility steps follow the authored range",
          "[editor][world][sequence-timeline]")
{
    TimelineFixture fixture;
    const QString cube = fixture.Place(QStringLiteral("Cube"), {});
    fixture.Open(cube);
    fixture.Timeline.CreateSequence();
    AnswerPrompt(fixture.Timeline, QStringLiteral("0 s to 1 s"), true);
    QToolButton& timing = fixture.Find<QToolButton>("worldSequenceTimingMenu");
    const auto chooseTiming = [&](const QString& text) {
        Q_EMIT timing.menu()->aboutToShow();
        for (QAction* action : timing.menu()->findChildren<QAction*>())
        {
            if (action->text().startsWith(text) == true)
            {
                action->trigger();
                return;
            }
        }
        FAIL("No timing command " << text.toStdString());
    };
    chooseTiming(QStringLiteral("Playback Range"));
    QComboBox& channel = fixture.Find<QComboBox>("worldSequenceChannel");
    QPushButton& key = fixture.Find<QPushButton>("worldSequenceKey");
    fixture.Seek(QStringLiteral("0 s"));
    channel.setCurrentIndex(channel.count() - 1);
    key.click();
    CHECK(fixture.Preview().IsHiddenBySequence(cube) == true);
    fixture.Trigger("worldSequenceEnd");
    CHECK(fixture.Timeline.GetPlayheadTick() == SECOND - 1);
    channel.setCurrentIndex(channel.count() - 2);
    key.click();
    CHECK(fixture.Preview().IsHiddenBySequence(cube) == false);
    fixture.Trigger("worldSequencePreviousFrame");
    CHECK(fixture.Preview().IsHiddenBySequence(cube) == true);
    // The hidden object keeps its identity and draws nothing.
    const RenderScene hidden = fixture.Preview().MakeSequencePreviewScene();
    REQUIRE(hidden.Objects.size() == fixture.Preview().Scene().Objects.size());
    CHECK(hidden.Objects[0].IsSequenceHidden == true);

    fixture.Trigger("worldSequenceStart");
    fixture.Trigger("worldSequencePlay");
    constexpr uint64 NANOSECONDS = 1'000'000'000;
    fixture.Timeline.AdvancePlayback(0);
    // One whole second is the first tick again, never the exclusive end.
    fixture.Timeline.AdvancePlayback(NANOSECONDS);
    CHECK(fixture.Timeline.GetPlayheadTick() == 0);
    fixture.Timeline.AdvancePlayback(2 * NANOSECONDS + NANOSECONDS / 4);
    CHECK(fixture.Timeline.GetPlayheadTick() == SECOND / 4);
    fixture.Trigger("worldSequencePlay");
    chooseTiming(QStringLiteral("Loop"));
    fixture.Trigger("worldSequencePlay");
    fixture.Timeline.AdvancePlayback(0);
    fixture.Timeline.AdvancePlayback(5 * NANOSECONDS);
    CHECK(fixture.Timeline.GetPlayheadTick() == SECOND - 1);
    CHECK(fixture.Timeline.IsPlaying() == false);
    fixture.CheckWorldUnchanged();
}

TEST_CASE("A timebase conversion is exact, undoable or names what must move first",
          "[editor][world][sequence-timeline]")
{
    TimelineFixture fixture;
    const QString cube = fixture.Place(QStringLiteral("Cube"), {});
    fixture.Open(cube);
    fixture.Timeline.CreateSequence();
    CHECK(fixture.Save().TicksPerSecond == sequencer::FLICKS_PER_SECOND);
    fixture.PoseKey(QStringLiteral("0.5 s"), QStringLiteral("position"), {0, 0, 0});
    fixture.PoseKey(QStringLiteral("705600001 t"), QStringLiteral("position"), {1, 0, 0});
    const uint64 track = TrackOf(fixture.Save(), sequencer::SequenceChannel::Translation).TrackId;
    QToolButton& timing = fixture.Find<QToolButton>("worldSequenceTimingMenu");
    const auto convert = [&](bool shouldAccept) {
        AnswerConfirmation(fixture.Timeline, QStringLiteral("705600001 t to 705600000 t"), shouldAccept);
        Q_EMIT timing.menu()->aboutToShow();
        for (QAction* action : timing.menu()->findChildren<QAction*>())
        {
            if (action->text() == QStringLiteral("Convert to 48000"))
            {
                action->trigger();
                return;
            }
        }
        FAIL("No conversion command");
    };
    convert(false);
    CHECK(fixture.Save().TicksPerSecond == sequencer::FLICKS_PER_SECOND);
    convert(true);
    const sequence::SequenceDocument converted = fixture.Save();
    CHECK(converted.TicksPerSecond == 48'000);
    CHECK(KeyTicks(converted, track) == QList<uint64>{24'000, 48'000});
    CHECK(fixture.Timeline.GetPlayheadTick() == 48'000);
    fixture.Trigger("worldSequenceUndoKey");
    CHECK(fixture.Save().TicksPerSecond == sequencer::FLICKS_PER_SECOND);
    CHECK(KeyTicks(fixture.Save(), track) == QList<uint64>{SECOND / 2, SECOND + 1});
}

TEST_CASE("A turn beyond half a circle offers the middle key it needs", "[editor][world][sequence-timeline]")
{
    TimelineFixture fixture;
    const QString cube = fixture.Place(QStringLiteral("Cube"), {{"x"_L1, 1}});
    fixture.Open(cube);
    fixture.Timeline.CreateSequence();
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("rotation"), {0, 0, 0});
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("rotation"), {0, 0, 270});
    CHECK(fixture.ProblemText().contains(QStringLiteral("270°")) == true);
    // Two keys alone turn the short way, through -45 degrees.
    fixture.Seek(QStringLiteral("0.5 s"));
    CHECK(fixture.Sampled(cube).Columns[0].Y == Catch::Approx(-math::Sqrt(0.5)));
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("rotation"), {0, 0, 90});
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("rotation"), {0, 0, 270});
    QPushButton& repair = fixture.Find<QPushButton>("worldSequenceRepair");
    REQUIRE(repair.isHidden() == false);
    CHECK(repair.text() == QStringLiteral("Add Middle Key at 0.5 s"));
    repair.click();
    fixture.Seek(QStringLiteral("0.5 s"));
    CHECK(fixture.Sampled(cube).Columns[0].X == Catch::Approx(-math::Sqrt(0.5)));
    fixture.Seek(QStringLiteral("0.25 s"));
    CHECK(fixture.Sampled(cube).Columns[0].Y > 0.9F);
    const math::Affine3 quarter = fixture.Sampled(cube);
    static_cast<void>(fixture.Save());
    fixture.OpenClip("clip.luseq.json");
    fixture.Seek(QStringLiteral("0.25 s"));
    CHECK(fixture.Sampled(cube) == quarter);
}

TEST_CASE("Reframing a take edits only cameras and returns to the previous view", "[editor][world][sequence-timeline]")
{
    TimelineFixture fixture;
    const QString cube = fixture.Place(QStringLiteral("Cube"), {});
    fixture.Open(cube);
    RenderPreview& preview = fixture.Preview();
    const ludus::gameplay::camera::CameraSample authored = preview.GetVisibleCameraSample();
    fixture.Timeline.CreateSequence();
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {0, 0, 0});
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("position"), {3, 0, 0});
    fixture.Seek(QStringLiteral("1 s"));
    const math::Affine3 take = fixture.Sampled(cube);
    QComboBox& view = fixture.Find<QComboBox>("worldSequenceCameraView");
    const auto choose = [&](int index) {
        view.setCurrentIndex(index);
        Q_EMIT view.activated(index);
    };
    // Without a camera the choice explains itself and offers one.
    choose(1);
    CHECK(view.currentIndex() == 0);
    CHECK(fixture.ProblemText().contains(QStringLiteral("no camera")) == true);
    fixture.Find<QPushButton>("worldSequenceRepair").click();
    fixture.Trigger("worldSequenceCameraKey");

    preview.Navigate(-1, {60, 10}, 1, false);
    fixture.Trigger("worldSequenceAddCamera");
    fixture.Trigger("worldSequenceCut");
    REQUIRE(fixture.Save().CameraSelection.GetSize() == 2);
    choose(1);
    CHECK(preview.IsShowingSequenceCamera() == true);
    const math::Vector3d shot = preview.GetVisibleCameraSample().Pose.Position;
    preview.Orbit(40, 0);
    CHECK(preview.GetVisibleCameraSample().Pose.Position == shot);
    fixture.Seek(QStringLiteral("0 s"));
    CHECK(preview.GetVisibleCameraSample().Pose.Position == authored.Pose.Position);

    // Pilot: navigation starts at the shot, a key keeps the new pose, and leaving restores the editor view.
    choose(0);
    const math::Vector3d editorEye = preview.GetVisibleCameraSample().Pose.Position;
    fixture.Seek(QStringLiteral("1.5 s"));
    choose(2);
    CHECK(preview.IsShowingSequenceCamera() == false);
    CHECK(preview.GetVisibleCameraSample().Pose.Position == shot);
    preview.Orbit(40, 0);
    const math::Vector3d reframed = preview.GetVisibleCameraSample().Pose.Position;
    CHECK(reframed != shot);
    fixture.Trigger("worldSequenceCameraKey");
    choose(1);
    CHECK(math::Length(preview.GetVisibleCameraSample().Pose.Position - reframed) < 1e-5);
    choose(0);
    CHECK(preview.GetVisibleCameraSample().Pose.Position == editorEye);
    fixture.Seek(QStringLiteral("1 s"));
    CHECK(fixture.Sampled(cube) == take);

    // Moving the cut stays between its neighbours.
    fixture.SelectRow(SequenceItemKind::CameraCut, QStringLiteral("1 s"));
    QLineEdit& time = fixture.Find<QLineEdit>("worldSequenceKeyTime");
    time.setText(QStringLiteral("0.5 s"));
    QTest::keyClick(&time, Qt::Key_Return);
    const sequence::SequenceDocument saved = fixture.Save();
    REQUIRE(saved.CameraSelection.GetSize() == 2);
    CHECK(saved.CameraSelection[1].StartTick == SECOND / 2);
    time.setText(QStringLiteral("9 s"));
    QTest::keyClick(&time, Qt::Key_Return);
    CHECK(fixture.ProblemText().contains(QStringLiteral("only between")) == true);
    fixture.CheckWorldUnchanged();
}

TEST_CASE("Lens values are typed as a camera labels them", "[editor][world][sequence-timeline][physical]")
{
    using Channel = sequencer::SequenceChannel;
    QString error;
    const auto parse = [&](Channel channel, const QString& text) {
        sequence::SequenceKey key{ .Channel = channel, .Optics = 7 };
        const bool isParsed = TryParseSequenceValue(text, key, error);
        return isParsed == true ? FormatSequenceValue(key) : error;
    };
    CHECK(parse(Channel::CameraFocalLength, QStringLiteral("50 mm")) == QStringLiteral("50 mm"));
    CHECK(parse(Channel::CameraFNumber, QStringLiteral("f/2.8")) == QStringLiteral("f/2.8"));
    CHECK(parse(Channel::CameraFNumber, QStringLiteral("4")) == QStringLiteral("f/4"));
    CHECK(parse(Channel::CameraExposureTime, QStringLiteral("1/50 s")) == QStringLiteral("1/50 s"));
    CHECK(parse(Channel::CameraExposureTime, QStringLiteral("0.02")) == QStringLiteral("1/50 s"));
    CHECK(parse(Channel::CameraIso, QStringLiteral("ISO 400")) == QStringLiteral("ISO 400"));
    CHECK(parse(Channel::CameraFocusDistance, QStringLiteral("2.5 m")) == QStringLiteral("2.5 m"));
    CHECK(parse(Channel::CameraFocusDistance, QStringLiteral("Infinity")) == QStringLiteral("infinity"));
    CHECK(parse(Channel::CameraFNumber, QStringLiteral("0")).startsWith(QStringLiteral("Enter")) == true);
    CHECK(parse(Channel::CameraIso, QStringLiteral("fast")).startsWith(QStringLiteral("Enter")) == true);
}

TEST_CASE("A physical sequence camera keeps its lens tracks through timeline edits",
          "[editor][world][sequence-timeline][physical]")
{
    namespace camera = ludus::gameplay::camera;
    TimelineFixture fixture;
    fixture.Open(fixture.Place(QStringLiteral("Cube"), {}));
    fixture.Timeline.CreateSequence();
    fixture.Trigger("worldSequenceAddCamera");
    sequence::SequenceDocument document = fixture.Save();
    sequence::SequenceBindingRecord& binding = document.Bindings[0];
    binding.HasPhysicalSettings = true;
    binding.Physical.Lens.Authority = camera::CameraFieldOfViewAuthority::FocalLength;
    binding.Physical.Lens.VerticalFov = 0;
    binding.Physical.Lens.FocalLengthMillimetres = 50;
    binding.Physical.Sensor.GateFit = camera::CameraGateFit::Horizontal;
    binding.Physical.Effects.DepthOfField = camera::CameraEffectPolicy::Physical;
    // Adding a track replaces the document's storage, so the settings compared below are a copy.
    const camera::PhysicalCameraSettings physical = binding.Physical;
    sequence::SequenceContentError error;
    const uint64 stopTrack = sequence::GetNextSequenceId(document);
    REQUIRE(sequence::TryAddSequenceTrack(
                {
                    .TrackId = stopTrack,
                    .BindingId = binding.BindingId,
                    .Channel = sequencer::SequenceChannel::CameraFNumber,
                },
                { .Channel = sequencer::SequenceChannel::CameraFNumber, .Optics = 2 },
                document,
                error) == sequence::SequenceContentStatus::Success);
    ludus::content::Bytes source;
    REQUIRE(sequence::TryWriteSequenceSource(document, source, error) == sequence::SequenceContentStatus::Success);
    QFile file(QDir(fixture.Root).filePath(QStringLiteral("clip.luseq.json")));
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(source.String().data(), static_cast<qint64>(source.String().size())) > 0);
    file.close();
    fixture.OpenClip("clip.luseq.json");
    fixture.SelectRow(SequenceItemKind::Key, QStringLiteral("0 s"));
    QLineEdit& value = fixture.Find<QLineEdit>("worldSequenceKeyValue");
    CHECK(value.text() == QStringLiteral("f/2"));
    value.setText(QStringLiteral("f/4"));
    QTest::keyClick(&value, Qt::Key_Return);

    // The sequence view shows the camera's optics; the World camera's settings do not describe it.
    QComboBox& view = fixture.Find<QComboBox>("worldSequenceCameraView");
    view.setCurrentIndex(1);
    Q_EMIT view.activated(1);
    RenderPreview& preview = fixture.Preview();
    REQUIRE(preview.IsShowingSequenceCamera() == true);
    CHECK(preview.GetVisibleCameraSample().Optics.ApertureDiameter == Catch::Approx(0.0125));
    // The sensor is fitted to the viewport's own shape, before and after a resize.
    const auto checkFit = [&]() {
        const float gateHeight = physical.Sensor.WidthMillimetres / preview.GetViewportAspect();
        CHECK(preview.GetVisibleCameraSample().Lens.VerticalFov ==
              Catch::Approx(2 * std::atan(gateHeight / (2 * physical.Lens.FocalLengthMillimetres))));
    };
    checkFit();
    preview.Resize(900, 300);
    checkFit();

    // A camera key stores the shot; the lens stays with the settings and their tracks.
    fixture.Seek(QStringLiteral("1 s"));
    fixture.Trigger("worldSequenceCameraKey");
    CHECK(fixture.ProblemText().isEmpty() == true);
    // A camera added from this view starts with its lens and no physical settings.
    fixture.Trigger("worldSequenceAddCamera");
    CHECK(fixture.ProblemText().isEmpty() == true);
    const sequence::SequenceDocument saved = fixture.Save();
    REQUIRE(saved.Bindings.GetSize() == 2);
    CHECK(saved.Bindings[0].HasPhysicalSettings == true);
    CHECK(saved.Bindings[1].HasPhysicalSettings == false);
    CHECK(TrackOf(saved, sequencer::SequenceChannel::CameraPosition).KeyCount == 1);
    CHECK(saved.LensKeys.IsEmpty() == true);
    sequence::SequenceKey key;
    REQUIRE(sequence::TryGetSequenceKey(saved, sequence::FindSequenceTrack(saved, stopTrack), 0, key) == true);
    CHECK(key.Optics == 4.0F);
}

TEST_CASE("Sequences of one World stay isolated and a missing target never drives another entity",
          "[editor][world][sequence-timeline]")
{
    TimelineFixture fixture;
    const QString first = fixture.Place(QStringLiteral("Cube"), {{"x"_L1, 1}}, QStringLiteral("Crate"));
    const QString second = fixture.Place(QStringLiteral("Cube"), {{"x"_L1, 2}}, QStringLiteral("Crate"));
    const QString third = fixture.Place(QStringLiteral("Cube"), {{"x"_L1, 3}}, QStringLiteral("Crate"));
    fixture.Open(first);
    const math::Affine3 firstRest = fixture.Sampled(first);
    const math::Affine3 secondRest = fixture.Sampled(second);
    fixture.Timeline.CreateSequence();
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {1, 5, 0});
    static_cast<void>(fixture.Save("first.luseq.json"));
    fixture.Select(second);
    fixture.Timeline.CreateSequence();
    CHECK(fixture.ProblemText().isEmpty() == true);
    CheckNear(fixture.Sampled(first), firstRest);
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {2, 7, 0});
    static_cast<void>(fixture.Save("second.luseq.json"));
    fixture.OpenClip("first.luseq.json");
    CHECK(fixture.Sampled(first).Translation.Y == Catch::Approx(5));
    CHECK(fixture.Sampled(second) == secondRest);
    const math::Affine3 posed = fixture.Sampled(first);

    // Delete the target while previewing: nothing else moves, and the repair is explicit.
    QString error;
    REQUIRE(fixture.World.RemoveEntity(first, error) == true);
    fixture.Reload();
    fixture.Select(third);
    CHECK(fixture.ProblemText().contains(QStringLiteral("not in this World")) == true);
    CHECK(fixture.Sampled(second) == secondRest);
    CHECK(fixture.Sampled(third).Translation.X == Catch::Approx(3));
    CHECK(fixture.Sampled(third).Translation.Y == Catch::Approx(0));
    CHECK(fixture.Row(SequenceItemKind::Track, QStringLiteral("Position")).parent()->text(2) ==
          QStringLiteral("missing target"));
    fixture.Find<QPushButton>("worldSequenceRepair").click();
    CHECK(fixture.ProblemText().isEmpty() == true);
    CHECK(fixture.Sampled(third) == posed);
    fixture.Trigger("worldSequenceUndoKey");
    CHECK(fixture.ProblemText().isEmpty() == false);
    // The preview keeps the last sample that worked instead of going blank or snapping back.
    CHECK(fixture.Sampled(third) == posed);

    // Removing the tracks deletes authored keys, so it says which and Cancel is the default.
    QPushButton& remove = fixture.Find<QPushButton>("worldSequenceAlternativeRepair");
    AnswerConfirmation(fixture.Timeline, QStringLiteral("Position (1 key)"), false);
    remove.click();
    CHECK(fixture.Save("first.luseq.json").Tracks.GetSize() == 1);
    CHECK(fixture.ProblemText().isEmpty() == false);
    AnswerConfirmation(fixture.Timeline, QStringLiteral("Position (1 key)"), true);
    remove.click();
    CHECK(fixture.Save("first.luseq.json").Tracks.IsEmpty() == true);
    CHECK(fixture.ProblemText().isEmpty() == true);
    fixture.Trigger("worldSequenceUndoKey");
    CHECK(fixture.Save("first.luseq.json").Tracks.GetSize() == 1);
}

TEST_CASE("Opening a sequence starts at its own range whatever timebase was open before",
          "[editor][world][sequence-timeline]")
{
    TimelineFixture fixture;
    fixture.Open(fixture.Place(QStringLiteral("Cube"), {}));
    fixture.Timeline.CreateSequence();
    sequence::SequenceDocument document = fixture.Save();
    const auto write = [&](const char* name, uint32 ticksPerSecond) {
        // Both files keep one sequence identity, as a clip reopened after a discarded conversion does.
        document.TicksPerSecond = ticksPerSecond;
        document.PlaybackStartTick = ticksPerSecond;
        document.PlaybackEndTick = uint64{4} * ticksPerSecond;
        ludus::content::Bytes bytes;
        sequence::SequenceContentError error;
        REQUIRE(sequence::TryWriteSequenceSource(document, bytes, error) == sequence::SequenceContentStatus::Success);
        QFile file(QDir(fixture.Root).filePath(QString::fromLatin1(name)));
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(bytes.String().data(), static_cast<qint64>(bytes.String().size())) > 0);
    };
    constexpr uint32 SLOW_TICKS = 24;
    constexpr uint32 FAST_TICKS = 48;
    write("slow.luseq.json", SLOW_TICKS);
    write("fast.luseq.json", FAST_TICKS);
    fixture.OpenClip("slow.luseq.json");
    CHECK(fixture.Timeline.GetPlayheadTick() == SLOW_TICKS);
    fixture.OpenClip("fast.luseq.json");
    CHECK(fixture.Timeline.GetPlayheadTick() == FAST_TICKS);
    fixture.OpenClip("slow.luseq.json");
    CHECK(fixture.Timeline.GetPlayheadTick() == SLOW_TICKS);
}

TEST_CASE("A position beyond the preview's precision is named and the last preview kept",
          "[editor][world][sequence-timeline]")
{
    // The near and far trial follows issue #1189, which cites Demofox, Demystifying Floating Point Precision.
    TimelineFixture fixture;
    const QString cube = fixture.Place(QStringLiteral("Cube"), {});
    fixture.Open(cube);
    fixture.Timeline.CreateSequence();
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {0.001, 0, 0});
    CHECK(fixture.Sampled(cube).Translation.X == Catch::Approx(0.001));
    const math::Affine3 accepted = fixture.Sampled(cube);
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {900'000, 0, 0});
    CHECK(fixture.ProblemText().contains(QStringLiteral("0.0625 m")) == true);
    CHECK(fixture.ProblemText().contains(QStringLiteral("Position")) == true);
    CHECK(fixture.Sampled(cube) == accepted);
    fixture.Trigger("worldSequenceUndoKey");
    CHECK(fixture.ProblemText().isEmpty() == true);
    CHECK(fixture.Sampled(cube) == accepted);
}

TEST_CASE("Apply Pose to World is a separate World edit after the preview stops", "[editor][world][sequence-timeline]")
{
    TimelineFixture fixture;
    const QString cube = fixture.Place(QStringLiteral("Cube"), {});
    fixture.Open(cube);
    fixture.Timeline.CreateSequence();
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {0, 6, 0});
    QSignalSpy applied(&fixture.Timeline, &WorldSequenceTimeline::ApplyPoseRequested);
    fixture.Trigger("worldSequenceApplyPose");
    CHECK(fixture.Timeline.IsPreviewing() == false);
    REQUIRE(applied.size() == 1);
    CHECK(applied[0][0].toString() == cube);
    CHECK(applied[0][1].toJsonObject().value("position"_L1) == QJsonArray{0, 6, 0});
    CHECK(fixture.Sampled(cube).Translation.Y == Catch::Approx(0));
    fixture.CheckWorldUnchanged();
}

TEST_CASE("The workspace keys cameras without a selected entity and rounds shown angles",
          "[editor][world][sequence-timeline]")
{
    constexpr int LOAD_TIMEOUT_MILLISECONDS = 30'000;
    const ludus::editor::tests::ScopedViewportMode mode(QByteArrayLiteral("offscreen"));
    if (PreviewViewport::CanPresent() == false)
    {
        SKIP("This Editor configuration has no Sequencer viewport.");
    }
    TimelineFixture fixture;
    const QString cube = fixture.Place(QStringLiteral("Cube"), {});
    fixture.Open(cube);
    WorldWorkspace workspace;
    workspace.SetProject(fixture.Root, 1);
    REQUIRE(workspace.Open(fixture.WorldPath) == true);
    REQUIRE(QTest::qWaitFor([&]() { return workspace.CanSave() == true; }, LOAD_TIMEOUT_MILLISECONDS) == true);
    workspace.CreateProjectSequence();
    QTreeWidget* entitiesOrNull = workspace.findChild<QTreeWidget*>(QStringLiteral("worldEntities"));
    QAction* cameraOrNull = workspace.findChild<QAction*>(QStringLiteral("worldSequenceAddCamera"));
    QPushButton* keyOrNull = workspace.findChild<QPushButton*>(QStringLiteral("worldSequenceKey"));
    REQUIRE(entitiesOrNull != nullptr);
    REQUIRE(cameraOrNull != nullptr);
    REQUIRE(keyOrNull != nullptr);
    entitiesOrNull->clearSelection();
    CHECK(QTest::qWaitFor([&]() { return cameraOrNull->isEnabled() == true && keyOrNull->isEnabled() == false; },
                          LOAD_TIMEOUT_MILLISECONDS) == true);

    fixture.Timeline.CreateSequence();
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("rotation"), {0, 270, 0});
    CHECK(fixture.Row(SequenceItemKind::Key, QStringLiteral("0 s")).text(2) == QStringLiteral("0, -90, 0°"));
}

TEST_CASE("Plants leave the picture while a sequence hides or moves their terrain",
          "[editor][world][sequence-timeline][foliage]")
{
    TimelineFixture fixture;
    const QString cube = fixture.Place(QStringLiteral("Cube"), {});
    const QString hills = fixture.PlacePlantedTerrain();
    fixture.Open(cube);
    REQUIRE(fixture.Preview().Scene().FoliageParts.isEmpty() == false);
    // What a render graph draws of the sample.
    const auto countDrawnParts = [&fixture]() {
        RenderGraphExtraction extraction;
        QString error;
        const bool isExtracted = MakeRenderGraphExtraction(fixture.Preview().MakeSequencePreviewScene(),
                                                           ludus::graphics::renderer::ViewDescription{},
                                                           1,
                                                           extraction,
                                                           error);
        INFO(error.toStdString());
        REQUIRE(isExtracted == true);
        qsizetype count = 0;
        for (const ludus::graphics::renderer::RenderGraphItem& item : extraction.Items)
        {
            count += item.FoliageOrNull != nullptr ? 1 : 0;
        }
        return count;
    };
    const qsizetype planted = countDrawnParts();
    REQUIRE(planted == fixture.Preview().Scene().FoliageParts.size());

    // Animating something else, or keying the terrain where it already is, leaves its plants alone.
    fixture.Timeline.CreateSequence();
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {0, 3, 0});
    CHECK(countDrawnParts() == planted);
    fixture.Select(hills);
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {0, -4, 0});
    CHECK(countDrawnParts() == planted);

    // Plants are cooked in World space, so they cannot follow the ground, and the timeline says so.
    const QLabel& status = fixture.Find<QLabel>("worldSequenceStatus");
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("position"), {2, -4, 0});
    CHECK(countDrawnParts() == 0);
    INFO(status.text().toStdString());
    CHECK(status.text().contains(QStringLiteral("The plants on Hills")) == true);
    fixture.Seek(QStringLiteral("0 s"));
    CHECK(countDrawnParts() == planted);
    CHECK(status.text().contains(QStringLiteral("plants")) == false);

    // Hiding the terrain hides what grows on it.
    QComboBox& channel = fixture.Find<QComboBox>("worldSequenceChannel");
    channel.setCurrentIndex(channel.count() - 1);
    fixture.Find<QPushButton>("worldSequenceKey").click();
    CHECK(fixture.Preview().IsHiddenBySequence(hills) == true);
    CHECK(countDrawnParts() == 0);
    fixture.Timeline.StopPreview();
    CHECK(countDrawnParts() == planted);
    fixture.CheckWorldUnchanged();
}

TEST_CASE("The offscreen viewport poses an object among plants and drops the plants of a moved terrain",
          "[editor][viewport][offscreen][gpu][sequence-viewport][foliage]")
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && defined(Q_OS_LINUX)
    constexpr int WIDTH = 320;
    constexpr int HEIGHT = 240;
    constexpr int TIMEOUT_MILLISECONDS = 120'000;
    const ludus::editor::tests::ScopedViewportMode mode(QByteArrayLiteral("offscreen"));
    ludus::graphics::rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            ludus::graphics::rhi::Shutdown();
        }
    } guard;
    TimelineFixture fixture(true);
    const QString cube = fixture.Place(QStringLiteral("Cube"), {{"x"_L1, -5}});
    const QString hills = fixture.PlacePlantedTerrain();
    fixture.Open({});
    PreviewViewport& viewport = fixture.Viewport();
    RenderPreview& preview = fixture.Preview();
    viewport.resize(WIDTH, HEIGHT);
    viewport.show();
    REQUIRE(preview.Start() == true);
    static_cast<void>(QTest::qWaitFor([&]() { return viewport.PresentedFrames() >= 2 || preview.Running() == false; },
                                      TIMEOUT_MILLISECONDS));
    if (preview.HasDevice() == false)
    {
        SKIP("[capability-unavailable:portable-raster] No Vulkan device (install lavapipe for this smoke test)");
    }
    INFO(preview.Status().toStdString());
    REQUIRE(viewport.PresentedFrames() >= 2);
    QWidget* canvasOrNull = viewport.findChild<QWidget*>(QStringLiteral("LudusOffscreenViewport"));
    REQUIRE(canvasOrNull != nullptr);
    // The cube stays in the left half, so the right half shows only ground, plants and background.
    const auto grabRight = [&]() {
        REQUIRE(QTest::qWaitFor(
                    [&]() {
                        return viewport.GetPresentedWorldLightingFrame().SequenceRevision ==
                               preview.GetSequencePreviewRevision();
                    },
                    TIMEOUT_MILLISECONDS) == true);
        const QImage image = canvasOrNull->grab().toImage().convertToFormat(QImage::Format_RGB32);
        return image.copy(image.width() / 2, 0, image.width() / 2, image.height());
    };
    const QImage authored = grabRight();
    fixture.Select(cube);
    fixture.Timeline.CreateSequence();
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {-5, 2, 0});
    fixture.Select({});
    CHECK(grabRight() == authored);

    // One centimetre barely moves the ground, so the difference is the plants that cannot follow it.
    fixture.Select(hills);
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {0, -3.99, 0});
    fixture.Select({});
    const QImage bare = grabRight();
    REQUIRE(bare.size() == authored.size());
    int changed = 0;
    for (int y = 0; y < bare.height(); ++y)
    {
        for (int x = 0; x < bare.width(); ++x)
        {
            changed += bare.pixel(x, y) == authored.pixel(x, y) ? 0 : 1;
        }
    }
    INFO(changed);
    CHECK(changed > bare.width() * bare.height() / 20);
    fixture.Timeline.StopPreview();
    CHECK(QTest::qWaitFor([&]() { return grabRight() == authored; }, TIMEOUT_MILLISECONDS) == true);
    CHECK(preview.Running() == true);
    fixture.CheckWorldUnchanged();
    preview.Stop();
#else
    SKIP("Offscreen Vulkan presentation is Linux-only");
#endif
}

TEST_CASE("The offscreen viewport presents tracked samples and keeps the last image through a failed edit",
          "[editor][viewport][offscreen][gpu][sequence-viewport]")
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW) && defined(Q_OS_LINUX)
    constexpr int WIDTH = 320;
    constexpr int HEIGHT = 240;
    constexpr int TIMEOUT_MILLISECONDS = 120'000;
    const ludus::editor::tests::ScopedViewportMode mode(QByteArrayLiteral("offscreen"));
    ludus::graphics::rhi::Shutdown();
    struct Guard final
    {
        ~Guard()
        {
            ludus::graphics::rhi::Shutdown();
        }
    } guard;
    TimelineFixture fixture(true);
    const QString left = fixture.Place(QStringLiteral("Cube"), {{"x"_L1, -5}});
    const QString right = fixture.Place(QStringLiteral("Cube"), {{"x"_L1, 5}});
    fixture.Open(left);
    PreviewViewport& viewport = fixture.Viewport();
    RenderPreview& preview = fixture.Preview();
    viewport.resize(WIDTH, HEIGHT);
    viewport.show();
    REQUIRE(preview.Start() == true);
    static_cast<void>(QTest::qWaitFor([&]() { return viewport.PresentedFrames() >= 2 || preview.Running() == false; },
                                      TIMEOUT_MILLISECONDS));
    if (preview.HasDevice() == false)
    {
        SKIP("[capability-unavailable:portable-raster] No Vulkan device (install lavapipe for this smoke test)");
    }
    INFO(preview.Status().toStdString());
    REQUIRE(viewport.PresentedFrames() >= 2);
    QWidget* canvasOrNull = viewport.findChild<QWidget*>(QStringLiteral("LudusOffscreenViewport"));
    REQUIRE(canvasOrNull != nullptr);
    const auto waitForRevision = [&]() {
        return QTest::qWaitFor(
            [&]() {
                return viewport.GetPresentedWorldLightingFrame().SequenceRevision ==
                       preview.GetSequencePreviewRevision();
            },
            TIMEOUT_MILLISECONDS);
    };
    const auto grab = [&]() { return canvasOrNull->grab().toImage().convertToFormat(QImage::Format_RGB32); };
    // The selection outline and gizmo follow the selected object, so judge only the other object's half.
    fixture.Select({});
    QApplication::processEvents();
    const QImage authored = grab();
    fixture.Select(right);
    fixture.Timeline.CreateSequence();
    fixture.PoseKey(QStringLiteral("0 s"), QStringLiteral("position"), {5, -3, 0});
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("position"), {5, 3, 0});
    fixture.Select({});
    fixture.Seek(QStringLiteral("0 s"));
    REQUIRE(waitForRevision() == true);
    const QImage low = grab();
    fixture.Seek(QStringLiteral("1 s"));
    REQUIRE(waitForRevision() == true);
    const QImage high = grab();
    const QRect leftHalf(0, 0, authored.width() / 2, authored.height());
    const QRect rightHalf(authored.width() / 2, 0, authored.width() / 2, authored.height());
    CHECK(low.copy(rightHalf) != high.copy(rightHalf));
    CHECK(low.copy(rightHalf) != authored.copy(rightHalf));
    CHECK(low.copy(leftHalf) == authored.copy(leftHalf));
    CHECK(high.copy(leftHalf) == authored.copy(leftHalf));
    // The timeline reads which sample the image shows from the presented frame itself.
    const QLabel& presentation = fixture.Find<QLabel>("worldSequencePresentation");
    CHECK(QTest::qWaitFor([&]() { return presentation.text().contains(QStringLiteral("showing 1 s")); }) == true);

    // Seeking back reaches the same image as arriving there the first time.
    fixture.Seek(QStringLiteral("0 s"));
    REQUIRE(waitForRevision() == true);
    CHECK(grab() == low);

    // A quick switch supersedes a pending candidate. A rejected revision leaves both views available.
    fixture.SelectRow(SequenceItemKind::Track, QStringLiteral("Position"));
    QToolButton& edit = fixture.Find<QToolButton>("worldSequenceEditMenu");
    Q_EMIT edit.menu()->aboutToShow();
    bool hasRestored = false;
    bool hasPresented = false;
    bool hasKept = false;
    const QString screenshot = qEnvironmentVariable("LUDUS_SEQUENCE_GENERATOR_SCREENSHOT");
    bool hasSavedImage = screenshot.isEmpty();
    QTimer::singleShot(0, &fixture.Timeline, [&]() {
        QWidget* dialogOrNull = QApplication::activeModalWidget();
        if (dialogOrNull == nullptr)
        {
            return;
        }
        QPlainTextEdit& controls = fixture.Find<QPlainTextEdit>("sequenceControls");
        QPushButton& generate = fixture.Find<QPushButton>("sequenceGeneratePreview");
        QCheckBox& original = fixture.Find<QCheckBox>("sequenceGeneratorOriginal");
        QLabel& shown = fixture.Find<QLabel>("sequenceGeneratorPresentation");
        controls.setPlainText(QStringLiteral("0 s: 5, 3, 0\n0.5 s: 5, 0, 0\n1 s: 5, -3, 0"));
        generate.click();
        original.click();
        hasRestored = waitForRevision() == true && grab() == low;
        original.click();
        hasPresented = waitForRevision() == true && grab() == high &&
                       QTest::qWaitFor([&]() { return shown.text().startsWith(QStringLiteral("Showing")); });
        if (screenshot.isEmpty() == false)
        {
            dialogOrNull->adjustSize();
            hasSavedImage = dialogOrNull->grab().save(screenshot);
        }
        controls.appendPlainText(QStringLiteral("1 s: 5, 0, 0"));
        generate.click();
        original.click();
        hasKept = waitForRevision() == true && grab() == low;
        original.click();
        hasKept = hasKept == true && waitForRevision() == true && grab() == high &&
                  fixture.Find<QPushButton>("sequenceGenerateApply").isEnabled() == false;
        dialogOrNull->close();
    });
    fixture.Trigger("worldSequenceGenerate");
    CHECK(hasRestored == true);
    CHECK(hasPresented == true);
    CHECK(hasKept == true);
    CHECK(hasSavedImage == true);
    REQUIRE(waitForRevision() == true);
    CHECK(grab() == low);

    // A preparation that fails keeps the last image on screen and says why.
    fixture.Seek(QStringLiteral("1 s"));
    REQUIRE(waitForRevision() == true);
    fixture.Select(right);
    fixture.PoseKey(QStringLiteral("1 s"), QStringLiteral("position"), {900'000, 3, 0});
    fixture.Select({});
    CHECK(fixture.ProblemText().isEmpty() == false);
    const uint64 frames = viewport.PresentedFrames();
    static_cast<void>(QTest::qWaitFor([&]() { return viewport.PresentedFrames() > frames + 1; }));
    CHECK(preview.Running() == true);
    CHECK(grab() == high);

    // Leaving the preview shows the authored World again.
    fixture.Trigger("worldSequenceUndoKey");
    fixture.Timeline.StopPreview();
    REQUIRE(QTest::qWaitFor([&]() { return grab() == authored; }, TIMEOUT_MILLISECONDS) == true);
    fixture.CheckWorldUnchanged();
    preview.Stop();
#else
    SKIP("Offscreen Vulkan presentation is Linux-only");
#endif
}
