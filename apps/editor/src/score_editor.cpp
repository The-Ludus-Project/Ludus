#include "internal/score_editor.h"
#include "design_tokens.h"
#include "internal/audio_preview.h"
#include "internal/flow_layout.h"
#include <ludus/audio/content/music_score.h>

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSlider>
#include <QVBoxLayout>

namespace ludus::editor
{
using namespace foundation;
namespace
{
constexpr qsizetype HISTORY_LIMIT = 32;
constexpr int32 RUN_LIMIT = 8;
constexpr int32 INTENSITY_PERCENT = 100;
constexpr int32 RUN_ROLE = Qt::UserRole;
constexpr int32 REVISION_ROLE = RUN_ROLE + 1;
constexpr int32 EDGE_ROLE = REVISION_ROLE + 1;
constexpr int32 HEADER_ROLE = EDGE_ROLE + 1;
constexpr int32 EVIDENCE_LINES = 10;
constexpr int32 SOURCE_COLUMNS = 72;
constexpr int32 SOURCE_LINES = 24;
constexpr int32 NO_EDGE = -1;
FlowLayout* AddRow(QVBoxLayout* layout)
{
    QWidget* row = new QWidget;
    FlowLayout* flow = new FlowLayout(row, design::SPACING_SMALL);
    flow->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(row);
    return flow;
}
QPushButton* AddButton(FlowLayout* row, const QString& text)
{
    QPushButton* button = new QPushButton(text);
    row->addWidget(button);
    return button;
}
QString StateFor(const QJsonObject& score, const QString& section)
{
    const QJsonArray states = score.value(QStringLiteral("states")).toArray();
    for (const QJsonValue& state : states)
    {
        if (state[QStringLiteral("section")].toString() == section)
        {
            return state[QStringLiteral("id")].toString();
        }
    }
    return {};
}
QString DescribeEdge(const QJsonObject& edge)
{
    return edge.value(QStringLiteral("from")).toString() + QStringLiteral(" → ") +
           edge.value(QStringLiteral("to")).toString();
}
QByteArray Encode(const QJsonObject& score)
{
    return QJsonDocument(score).toJson(QJsonDocument::Compact);
}
QString ValueText(const QJsonValue& value)
{
    if (value.isString() == true)
    {
        return value.toString();
    }
    const QByteArray encoded = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(encoded.mid(1, encoded.size() - 2));
}
} // namespace
ScoreEditor::ScoreEditor(AudioPreview* preview, QWidget* parent) : QWidget(parent), mPreview(preview)
{
    QVBoxLayout* layout = new QVBoxLayout(this);
    mSummary = new QLabel;
    mSummary->setWordWrap(true);
    layout->addWidget(mSummary);
    FlowLayout* edits = AddRow(layout);
    mUndo = AddButton(edits, QStringLiteral("Undo"));
    mRedo = AddButton(edits, QStringLiteral("Redo"));
    connect(mUndo, &QPushButton::clicked, this, [this]() {
        --mIndex;
        refresh();
    });
    connect(mRedo, &QPushButton::clicked, this, [this]() {
        ++mIndex;
        refresh();
    });
    connect(AddButton(edits, QStringLiteral("Edit score JSON")),
            &QPushButton::clicked,
            this,
            &ScoreEditor::editDocument);
    QFormLayout* properties = new QFormLayout;
    properties->setRowWrapPolicy(QFormLayout::WrapLongRows);
    layout->addLayout(properties);
    mProperty = new QComboBox;
    mProperty->setObjectName(QStringLiteral("score-property"));
    properties->addRow(QStringLiteral("Properties"), mProperty);
    QPushButton* edit = new QPushButton(QStringLiteral("Edit properties"));
    properties->addRow(edit);
    connect(edit, &QPushButton::clicked, this, &ScoreEditor::editProperties);
    mCue = new QComboBox;
    mCue->setObjectName(QStringLiteral("score-cue"));
    properties->addRow(QStringLiteral("Transition"), mCue);
    mChoice = new QComboBox;
    mChoice->setObjectName(QStringLiteral("score-choice"));
    mChoice->addItems({QStringLiteral("As authored"), QStringLiteral("Next beat"), QStringLiteral("Next bar")});
    properties->addRow(QStringLiteral("Try timing"), mChoice);
    mTiming = new QComboBox;
    mTiming->setObjectName(QStringLiteral("score-delivery"));
    mTiming->addItems({QStringLiteral("On time"), QStringLiteral("After the first beat")});
    properties->addRow(QStringLiteral("Send request"), mTiming);
    FlowLayout* comparisons = AddRow(layout);
    mAudition = AddButton(comparisons, QStringLiteral("Audition transition"));
    mApply = AddButton(comparisons, QStringLiteral("Apply timing"));
    connect(mCue, &QComboBox::currentIndexChanged, this, &ScoreEditor::resetChoice);
    connect(mChoice, &QComboBox::currentIndexChanged, this, [this]() {
        mApply->setEnabled(mChoice->currentIndex() > 0 && mCue->currentIndex() >= 0 &&
                           alternative() != current().Score);
    });
    connect(mApply, &QPushButton::clicked, this, [this]() { apply(alternative()); });
    connect(AddButton(comparisons, QStringLiteral("Discard timing")),
            &QPushButton::clicked,
            this,
            &ScoreEditor::resetChoice);
    connect(mAudition, &QPushButton::clicked, this, [this]() { audition(true); });
    connect(AddButton(comparisons, QStringLiteral("Find result")),
            &QPushButton::clicked,
            this,
            &ScoreEditor::findResult);
    FlowLayout* playback = AddRow(layout);
    QPushButton* play = AddButton(playback, QStringLiteral("Play score"));
    connect(play, &QPushButton::clicked, this, [this]() { audition(false); });
    connect(AddButton(playback, QStringLiteral("Stop score")), &QPushButton::clicked, this, &ScoreEditor::Stop);
    mIntensity = new QSlider(Qt::Horizontal);
    mIntensity->setObjectName(QStringLiteral("score-intensity"));
    mIntensity->setRange(0, INTENSITY_PERCENT);
    mIntensity->setAccessibleName(QStringLiteral("Intensity"));
    playback->addWidget(new QLabel(QStringLiteral("Intensity")));
    playback->addWidget(mIntensity);
    connect(mIntensity, &QSlider::valueChanged, this, [this](int32 value) {
        if (mPlaying != 0)
        {
            mPreview->Control(
            {
                .Operation = ScoreControl::Action::Intensity,
                .Id = {},
                .Intensity = static_cast<float32>(value) / INTENSITY_PERCENT,
                .Run = mPlaying,
            });
        }
    });
    mControls = new QVBoxLayout;
    layout->addLayout(mControls);
    mMessage = new QLabel;
    mMessage->setWordWrap(true);
    layout->addWidget(mMessage);
    QLabel* heading = new QLabel(QStringLiteral("Auditions · frames from start · activate a result to locate its cue"));
    heading->setWordWrap(true);
    layout->addWidget(heading);
    mEvidence = new QListWidget;
    mEvidence->setObjectName(QStringLiteral("score-evidence"));
    mEvidence->setMinimumHeight(fontMetrics().height() * EVIDENCE_LINES);
    mEvidence->setWordWrap(true);
    layout->addWidget(mEvidence);
    connect(mEvidence, &QListWidget::itemActivated, this, &ScoreEditor::followResult);
    connect(mPreview, &AudioPreview::Transport, this, &ScoreEditor::showRun, Qt::QueuedConnection);
    connect(
        mPreview,
        &AudioPreview::Rejected,
        this,
        [this](uint64 run, uint64 retainedRun) {
            if (run == mPlaying)
            {
                mPlaying = retainedRun;
                mMessage->setText(retainedRun == 0
                                      ? QStringLiteral("Preview failed. See the audition details below.")
                                      : QStringLiteral("Preview failed. Run %1 is still playing.").arg(retainedRun));
            }
        },
        Qt::QueuedConnection);
#if defined(Q_OS_WASM) || defined(Q_OS_WIN)
    play->setDisabled(true);
    mAudition->setToolTip(QStringLiteral("Score playback requires Linux or macOS."));
    play->setToolTip(mAudition->toolTip());
#endif
}
const ScoreEditor::Revision& ScoreEditor::current() const
{
    return mHistory.at(mIndex);
}
QByteArray ScoreEditor::Document() const
{
    return Encode(current().Score);
}
QByteArray ScoreEditor::MakeScore(const QByteArray& id, const QString& source, int32 end)
{
    // Validated catalog IDs contain no JSON metacharacters.
    return QStringLiteral(R"({
        "version":2,"id":"%1","bus":"music","priority":6,"gain":1,
        "tempo":{"numerator":120,"denominator":1},"meter":{"beats":4,"unit":4},
        "initial_state":"exploring","states":[{"id":"exploring","section":"explore"},{"id":"combat","section":"battle"}],
        "sections":[{"id":"explore","loop_begin_frame":0,"loop_end_frame":%3,
            "layers":[{"source":"%2","gain_curve":[[0,1],[1,1]]}]},
            {"id":"battle","loop_begin_frame":0,"loop_end_frame":%3,
            "layers":[{"source":"%2","gain_curve":[[0,0.5],[1,1]]}]}],
        "transitions":[{"from":"explore","to":"battle","quantize":"beat","fade_frames":0},
            {"from":"battle","to":"explore","quantize":"bar","fade_frames":0}],
        "layer_ramp_frames":240,"max_stingers":0,"stingers":[]
    })")
        .arg(QString::fromUtf8(id), source)
        .arg(end)
        .toUtf8();
}
void ScoreEditor::Open(const QString& root, const QByteArray& json)
{
    mRoot = root;
    mSaved = {QJsonDocument::fromJson(json).object(), ++mRevision};
    mEvidence->clear();
    mPlaying = 0;
    mIsPreparing = false;
    mIntensity->setValue(0);
    mTiming->setCurrentIndex(0);
    Discard();
}
void ScoreEditor::Discard()
{
    mHistory = {mSaved};
    mIndex = 0;
    refresh();
}
void ScoreEditor::MarkSaved()
{
    mSaved = current();
    Q_EMIT Changed(false);
}
void ScoreEditor::Stop()
{
    mPreview->Stop();
    if (mIsPreparing == true)
    {
        showRun(mPlaying, QStringLiteral("Stopped before transport was available."));
    }
    mPlaying = 0;
    mMessage->setText(QStringLiteral("Stopped. Auditions remain available below."));
}
bool ScoreEditor::validate(const QByteArray& json, QString& outReason) const
{
    audio::content::MusicScore parsed;
    content::Diagnostic diagnostic;
    if (json.size() > static_cast<qsizetype>(content::MAX_DOCUMENT_BYTES) ||
        audio::content::ReadMusicScore({json.constData(), static_cast<usize>(json.size())}, parsed, diagnostic) !=
            content::Status::Ok)
    {
        outReason = QStringLiteral("Check %1. Use valid IDs, aligned loop ranges, ascending gain curves and at most "
                                   "four layers across each transition.")
                        .arg(QString::fromUtf8(diagnostic.Field));
        return false;
    }
    if (parsed.Id.View() != mSaved.Score.value(QStringLiteral("id")).toString().toUtf8().constData())
    {
        outReason = QStringLiteral("Keep the catalog ID %1.").arg(mSaved.Score.value(QStringLiteral("id")).toString());
        return false;
    }
    return true;
}
void ScoreEditor::apply(const QJsonObject& candidate)
{
    QString reason;
    if (validate(Encode(candidate), reason) == false)
    {
        mMessage->setText(reason);
        return;
    }
    if (candidate == current().Score)
    {
        return;
    }
    mHistory.resize(mIndex + 1);
    mHistory.append({candidate, ++mRevision});
    if (mHistory.size() > HISTORY_LIMIT)
    {
        mHistory.removeFirst();
    }
    mIndex = mHistory.size() - 1;
    refresh();
}
void ScoreEditor::editDocument()
{
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("Edit score JSON"));
    QVBoxLayout* layout = new QVBoxLayout(&dialog);
    QPlainTextEdit* text = new QPlainTextEdit(QString::fromUtf8(QJsonDocument(current().Score).toJson()));
    text->setMinimumSize(fontMetrics().averageCharWidth() * SOURCE_COLUMNS, fontMetrics().height() * SOURCE_LINES);
    layout->addWidget(text);
    QLabel* error = new QLabel;
    error->setWordWrap(true);
    layout->addWidget(error);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&]() {
        const QByteArray json = text->toPlainText().toUtf8();
        QString reason;
        if (validate(json, reason) == false)
        {
            error->setText(reason);
            return;
        }
        apply(QJsonDocument::fromJson(json).object());
        dialog.accept();
    });
    dialog.exec();
}
void ScoreEditor::editProperties()
{
    const QStringList path = mProperty->currentData().toStringList();
    QJsonObject candidate = current().Score;
    const QString table = path.first();
    QJsonArray rows = candidate.value(table).toArray();
    const int32 index = path.value(1).toInt();
    QJsonObject record = path.size() == 1 ? candidate.value(table).toObject() : rows.at(index).toObject();
    QJsonArray layers = record.value(QStringLiteral("layers")).toArray();
    const int32 layer = path.value(2).toInt();
    const bool isLayer = path.size() > 2;
    const QJsonObject fields = isLayer == true ? layers.at(layer).toObject() : record;
    QDialog dialog(this);
    dialog.setWindowTitle(mProperty->currentText());
    QFormLayout* form = new QFormLayout(&dialog);
    QList<QLineEdit*> edits;
    for (const QString& key : fields.keys())
    {
        if (key == QStringLiteral("layers"))
        {
            continue;
        }
        QLineEdit* field = new QLineEdit(ValueText(fields.value(key)));
        field->setObjectName(key);
        field->setMinimumWidth(fontMetrics().averageCharWidth() * SOURCE_COLUMNS / 2);
        form->addRow(QString(key).replace(QLatin1Char('_'), QLatin1Char(' ')), field);
        edits.append(field);
    }
    QLabel* error = new QLabel;
    error->setWordWrap(true);
    form->addRow(error);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&]() {
        QJsonObject edited = fields;
        for (QLineEdit* field : edits)
        {
            const QString key = field->objectName();
            if (fields.value(key).isString() == true)
            {
                edited.insert(key, field->text());
                continue;
            }
            const QJsonArray parsed = QJsonDocument::fromJson("[" + field->text().toUtf8() + "]").array();
            if (parsed.size() != 1 || parsed.first().type() != fields.value(key).type())
            {
                error->setText(QStringLiteral("Enter %1 in the form %2.").arg(key, ValueText(fields.value(key))));
                return;
            }
            edited.insert(key, parsed.first());
        }
        if (path.size() == 1)
        {
            candidate.insert(table, edited);
        }
        else
        {
            if (isLayer == true)
            {
                layers.replace(layer, edited);
                record.insert(QStringLiteral("layers"), layers);
                edited = record;
            }
            rows.replace(index, edited);
            candidate.insert(table, rows);
        }
        QString reason;
        if (validate(Encode(candidate), reason) == false)
        {
            error->setText(reason + QStringLiteral(" Use Edit score JSON to change linked IDs together."));
            return;
        }
        apply(candidate);
        dialog.accept();
    });
    dialog.exec();
}
void ScoreEditor::refresh()
{
    const QJsonObject& score = current().Score;
    mSummary->setText(QStringLiteral("%1 · revision %2    %3/%4 BPM    %5/%6 meter    starts in %7")
                          .arg(score.value(QStringLiteral("id")).toString())
                          .arg(current().Number)
                          .arg(score[QStringLiteral("tempo")][QStringLiteral("numerator")].toInt())
                          .arg(score[QStringLiteral("tempo")][QStringLiteral("denominator")].toInt())
                          .arg(score[QStringLiteral("meter")][QStringLiteral("beats")].toInt())
                          .arg(score[QStringLiteral("meter")][QStringLiteral("unit")].toInt())
                          .arg(score[QStringLiteral("initial_state")].toString()));
    mUndo->setEnabled(mIndex > 0);
    mRedo->setEnabled(mIndex + 1 < mHistory.size());
    const QVariant previous = mProperty->currentData();
    const QString edge = mCue->currentData().toString();
    mProperty->clear();
    mCue->clear();
    mProperty->addItem(QStringLiteral("Tempo"), QStringList{QStringLiteral("tempo")});
    mProperty->addItem(QStringLiteral("Meter"), QStringList{QStringLiteral("meter")});
    while (mControls->count() != 0)
    {
        QLayoutItem* item = mControls->takeAt(0);
        item->widget()->hide();
        item->widget()->deleteLater();
        delete item;
    }
    FlowLayout* controls = AddRow(mControls);
    for (const QString& table : {QStringLiteral("sections"),
                                 QStringLiteral("states"),
                                 QStringLiteral("transitions"),
                                 QStringLiteral("stingers")})
    {
        const QJsonArray entries = score.value(table).toArray();
        for (int32 i = 0; i < entries.size(); ++i)
        {
            const QJsonObject entry = entries.at(i).toObject();
            const QString id = entry.value(QStringLiteral("id")).toString();
            const QStringList path{table, QString::number(i)};
            if (table == QStringLiteral("transitions"))
            {
                const QString name = DescribeEdge(entry);
                const QString label = name + QStringLiteral(" · ") + entry.value(QStringLiteral("quantize")).toString();
                mCue->addItem(label, name);
                mProperty->addItem(QStringLiteral("Transition · ") + label, path);
            }
            else
            {
                mProperty->addItem(table + QStringLiteral(" · ") + id, path);
            }
            if (table == QStringLiteral("sections"))
            {
                const QJsonArray layers = entry.value(QStringLiteral("layers")).toArray();
                for (int32 j = 0; j < layers.size(); ++j)
                {
                    QStringList layerPath = path;
                    layerPath.append(QString::number(j));
                    mProperty->addItem(QStringLiteral("%1 · layer %2 · %3")
                                           .arg(id)
                                           .arg(j + 1)
                                           .arg(layers.at(j)[QStringLiteral("source")].toString()),
                                       layerPath);
                }
            }
            if (table == QStringLiteral("states") || table == QStringLiteral("stingers"))
            {
                const bool isState = table == QStringLiteral("states");
                QPushButton* trigger =
                    AddButton(controls,
                              (isState == true ? QStringLiteral("State · ") : QStringLiteral("Stinger · ")) + id);
                connect(trigger, &QPushButton::clicked, this, [this, id, isState]() {
                    if (mPlaying == 0)
                    {
                        mMessage->setText(QStringLiteral("Play the score before triggering a state or stinger."));
                        return;
                    }
                    if (mIsPreparing == true)
                    {
                        mMessage->setText(QStringLiteral("Wait for the beat grid before triggering a control."));
                        return;
                    }
                    const QListWidgetItem* activeOrNull = playingItem();
                    if (isState == true && activeOrNull != nullptr && activeOrNull->data(EDGE_ROLE).toInt() >= 0)
                    {
                        mMessage->setText(QStringLiteral(
                            "Use Play score for manual state changes. Audition follows the selected transition."));
                        return;
                    }
                    mPreview->Control(
                    {
                        .Operation = isState == true ? ScoreControl::Action::State : ScoreControl::Action::Stinger,
                        .Id = id.toUtf8(),
                        .Run = mPlaying,
                    });
                });
            }
        }
    }
    const int32 propertyIndex = mProperty->findData(previous);
    if (propertyIndex >= 0)
    {
        mProperty->setCurrentIndex(propertyIndex);
    }
    const int32 cueIndex = mCue->findData(edge);
    if (cueIndex >= 0)
    {
        mCue->setCurrentIndex(cueIndex);
    }
    resetChoice();
    if (mPlaying != 0)
    {
        Stop();
    }
    mMessage->setText(
        QStringLiteral("Play the score for live controls or audition a transition from its source section."));
    Q_EMIT Changed(current().Score != mSaved.Score);
}
void ScoreEditor::resetChoice()
{
    mChoice->setCurrentIndex(0);
    mApply->setEnabled(false);
    mAudition->setEnabled(mCue->currentIndex() >= 0);
#if defined(Q_OS_WASM) || defined(Q_OS_WIN)
    mAudition->setEnabled(false);
#endif
}
QJsonObject ScoreEditor::alternative() const
{
    QJsonObject draft = current().Score;
    const int32 index = mCue->currentIndex();
    if (index >= 0 && mChoice->currentIndex() > 0)
    {
        QJsonArray edges = draft.value(QStringLiteral("transitions")).toArray();
        QJsonObject edge = edges.at(index).toObject();
        edge.insert(QStringLiteral("quantize"),
                    mChoice->currentIndex() == 1 ? QStringLiteral("beat") : QStringLiteral("bar"));
        edges.replace(index, edge);
        draft.insert(QStringLiteral("transitions"), edges);
    }
    return draft;
}
void ScoreEditor::audition(bool shouldFollowCue)
{
    QJsonObject draft = shouldFollowCue == true ? alternative() : current().Score;
    QString destination;
    QString description = QStringLiteral("Play score");
    const int32 index = shouldFollowCue == true ? mCue->currentIndex() : NO_EDGE;
    if (index >= 0)
    {
        const QJsonObject edge = draft.value(QStringLiteral("transitions")).toArray().at(index).toObject();
        const QString start = StateFor(draft, edge.value(QStringLiteral("from")).toString());
        destination = StateFor(draft, edge.value(QStringLiteral("to")).toString());
        if (start.isEmpty() == true || destination.isEmpty() == true)
        {
            mMessage->setText(QStringLiteral("Map a state to each end of this transition in Edit score JSON."));
            return;
        }
        draft.insert(QStringLiteral("initial_state"), start);
        description = QStringLiteral("%1 · %2 · %3 · %4")
                          .arg(DescribeEdge(edge),
                               edge.value(QStringLiteral("quantize")).toString(),
                               mChoice->currentIndex() == 0 ? QStringLiteral("authored") : QStringLiteral("trial"),
                               mTiming->currentText());
    }
    if (mIsPreparing == true)
    {
        showRun(mPlaying, QStringLiteral("Superseded before transport was available."));
    }
    if (mEvidence->count() == RUN_LIMIT)
    {
        delete mEvidence->takeItem(RUN_LIMIT - 1);
    }
    mPlaying = ++mRun;
    QListWidgetItem* item = new QListWidgetItem;
    item->setData(RUN_ROLE, QVariant::fromValue(mRun));
    item->setData(REVISION_ROLE, QVariant::fromValue(current().Number));
    item->setData(EDGE_ROLE, index);
    item->setData(HEADER_ROLE,
                  QStringLiteral("%1 · revision %2 · run %3 · %4")
                      .arg(draft.value(QStringLiteral("id")).toString())
                      .arg(current().Number)
                      .arg(mRun)
                      .arg(description));
    mEvidence->insertItem(0, item);
    mEvidence->setCurrentRow(0);
    showRun(mRun, QStringLiteral("Preparing…"), true);
    mPreview->Audition(
    {
        .Root = mRoot.toUtf8(),
        .Id = draft.value(QStringLiteral("id")).toString().toUtf8(),
        .Json = Encode(draft),
        .Destination = destination.toUtf8(),
        .Run = mRun,
        .Intensity = static_cast<float32>(mIntensity->value()) / INTENSITY_PERCENT,
        .IsLate = mTiming->currentIndex() == 1,
    });
    mMessage->setText(QStringLiteral("Audition changes playback only. Apply timing to edit this score."));
}
QListWidgetItem* ScoreEditor::playingItem() const
{
    for (int32 i = 0; i < mEvidence->count(); ++i)
    {
        QListWidgetItem* item = mEvidence->item(i);
        if (item->data(RUN_ROLE).toULongLong() == mPlaying)
        {
            return item;
        }
    }
    return nullptr;
}
void ScoreEditor::showRun(uint64 run, const QString& message, bool isPreparing)
{
    if (run != mPlaying)
    {
        return;
    }
    mIsPreparing = isPreparing;
    QListWidgetItem* itemOrNull = playingItem();
    if (itemOrNull != nullptr)
    {
        itemOrNull->setText(itemOrNull->data(HEADER_ROLE).toString() + QLatin1Char('\n') + message);
        itemOrNull->setToolTip(itemOrNull->text());
    }
}
void ScoreEditor::findResult()
{
    for (int32 i = 0; i < mEvidence->count(); ++i)
    {
        const QListWidgetItem* item = mEvidence->item(i);
        if (item->data(REVISION_ROLE).toULongLong() == current().Number &&
            item->data(EDGE_ROLE).toInt() == mCue->currentIndex())
        {
            mEvidence->setCurrentRow(i);
            mEvidence->setFocus();
            return;
        }
    }
    mMessage->setText(QStringLiteral("Audition this transition to record a result for the current revision."));
}
void ScoreEditor::followResult()
{
    const QListWidgetItem* itemOrNull = mEvidence->currentItem();
    if (itemOrNull == nullptr)
    {
        return;
    }
    if (itemOrNull->data(REVISION_ROLE).toULongLong() != current().Number || itemOrNull->data(EDGE_ROLE).toInt() < 0)
    {
        mMessage->setText(
            QStringLiteral("Read-only playback evidence. Choose a transition from this revision to locate its cue."));
        return;
    }
    mCue->setCurrentIndex(itemOrNull->data(EDGE_ROLE).toInt());
    mCue->setFocus();
}
} // namespace ludus::editor
