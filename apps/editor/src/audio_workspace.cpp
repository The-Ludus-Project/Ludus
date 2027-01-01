#include "internal/audio_workspace.h"
#include "design_tokens.h"
#include "internal/editor_files.h"
#include "internal/flow_layout.h"
#include "internal/item_selection.h"
#include "internal/score_editor.h"
#include "internal/settings_page.h"
#include "internal/state_view.h"

#include <ludus/audio/audio_types.h>
#include <ludus/audio/content/definitions.h>
#include <ludus/audio/content/music_score.h>

#include <QCheckBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QVBoxLayout>
#include <QVariant>
#include <algorithm>
#include <initializer_list>

namespace ludus::editor
{
using namespace foundation;
namespace
{
/// Decimal places the gain field accepts; gain is a linear factor in [0, 1].
constexpr int32 GAIN_DECIMALS = 4;
/// Decimal places the gain field always shows. Further places appear only when the value has them, so 1 reads "1.00"
/// and 0.8512 keeps its four places.
constexpr int32 GAIN_DISPLAYED_DECIMALS = 2;
/// The narrowest the resource list shrinks to beside the form, in average characters of the font.
constexpr int32 LIST_MINIMUM_CHARACTERS = 20;
/// How wide the list starts beside the form, in average characters of the font: room for an ID such as
/// "sound/footstep-grass" without shortening it. The form keeps the rest.
constexpr int32 LIST_PREFERRED_CHARACTERS = 34;
/// The most of the splitter's width the list starts with, as a share, so a narrow window still leaves the form room.
constexpr int32 LIST_MAXIMUM_SHARE = 2;
constexpr int32 LIST_SHARE_TOTAL = 5;
/// Shares of the splitter's height the list and the form start with when stacked.
constexpr int32 STACKED_LIST_SHARE = 2;
constexpr int32 STACKED_DETAIL_SHARE = 3;
/// The pages of the detail stack.
constexpr int32 EMPTY_PAGE = 0;
constexpr int32 FORM_PAGE = 1;
constexpr int32 SCORE_PAGE = 2;
constexpr int32 MAX_LOOP_INPUT = 2147483647;
/// A gain field that drops trailing zeros beyond GAIN_DISPLAYED_DECIMALS from what it shows. Only the text changes: the
/// value keeps GAIN_DECIMALS places, and typing any of them is still accepted.
class GainSpinBox final : public QDoubleSpinBox
{
public:
    using QDoubleSpinBox::QDoubleSpinBox;
    [[nodiscard]] QString textFromValue(double value) const override
    {
        QString text = locale().toString(value, 'f', decimals());
        const qsizetype pointIndex = text.indexOf(locale().decimalPoint());
        if (pointIndex < 0)
        {
            return text;
        }
        const qsizetype shortest = pointIndex + 1 + GAIN_DISPLAYED_DECIMALS;
        while (text.size() > shortest && text.endsWith(QLatin1Char('0')) == true)
        {
            text.chop(1);
        }
        return text;
    }
};
/// Largest attenuation distance the spatial fields accept, in world units.
constexpr float64 MAXIMUM_DISTANCE_INPUT = 1e9;
class Wave final : public QWidget
{
public:
    explicit Wave(QWidget* parent) : QWidget(parent)
    {
        setMinimumHeight(80);
    }
    QVector<float32> Peaks;
    uint64 Frames = 0;
    QLineEdit* Begin = nullptr;
    QLineEdit* End = nullptr;
    bool MovingBegin = true;
    void Move(const QMouseEvent* event)
    {
        if (Frames == 0 || width() == 0)
        {
            return;
        }
        const auto x = event->position().x();
        const auto frame = static_cast<uint64>((x < 0         ? 0
                                                : x > width() ? width()
                                                              : x) /
                                               width() * static_cast<float64>(Frames));
        (MovingBegin ? Begin : End)->setText(QString::number(frame));
        Q_EMIT(MovingBegin ? Begin : End)->textEdited(QString::number(frame));
        update();
    }

protected:
    void mousePressEvent(QMouseEvent* event) override
    {
        MovingBegin = event->button() != Qt::RightButton;
        Move(event);
    }
    void mouseMoveEvent(QMouseEvent* event) override
    {
        Move(event);
    }
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), QColor(30, 35, 40));
        painter.setPen(QColor(80, 190, 170));
        if (Peaks.isEmpty())
        {
            return;
        }
        const float32 center = static_cast<float32>(height()) / 2;
        for (qsizetype i = 0; i < Peaks.size(); ++i)
        {
            const int x = static_cast<int>(i * width() / Peaks.size());
            const float32 peak = Peaks[i] < 1 ? Peaks[i] : 1;
            painter.drawLine(x, static_cast<int>(center - center * peak), x, static_cast<int>(center + center * peak));
        }
        if (Frames != 0)
        {
            painter.setPen(QColor(240, 180, 80));
            for (const auto* value : {Begin, End})
            {
                const auto x = static_cast<int>(static_cast<float64>(value->text().toULongLong()) /
                                                static_cast<float64>(Frames) * width());
                painter.drawLine(x, 0, x, height());
            }
        }
    }
};
std::string_view View(const QByteArray& bytes)
{
    return {bytes.constData(), static_cast<usize>(bytes.size())};
}
QString Name(std::string_view value)
{
    return QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size()));
}
bool InspectScoreSource(std::string_view root,
                        const content::Catalog& catalog,
                        const content::ResourceId& id,
                        audio::SourceInfo& outInfo,
                        QString& outReason)
{
    const content::Resource* sourceOrNull = catalog.Find(id.View());
    if (sourceOrNull == nullptr ||
        audio::content::InspectSourceFile(root, *sourceOrNull, outInfo) != content::Status::Ok)
    {
        outReason =
            QStringLiteral("Restore %1 as a readable WAV or FLAC source or change the reference.").arg(Name(id.View()));
        return false;
    }
    return true;
}
bool ValidateStinger(std::string_view root,
                     const content::Catalog& catalog,
                     const content::ResourceId& id,
                     QString& outReason)
{
    const content::Resource* resourceOrNull = catalog.Find(id.View());
    content::Bytes bytes;
    content::Diagnostic diagnostic;
    audio::content::Sound sound;
    audio::app::EventDescriptor descriptor;
    if (resourceOrNull == nullptr || resourceOrNull->Type != content::Kind::Sound ||
        content::ReadFile(root, resourceOrNull->Path.View(), content::MAX_DOCUMENT_BYTES, bytes) !=
            content::Status::Ok ||
        audio::content::ReadSound(bytes.String(), sound, diagnostic) != content::Status::Ok ||
        sound.Id.View() != id.View())
    {
        outReason =
            QStringLiteral("Restore the sound definition for %1 or select another stinger.").arg(Name(id.View()));
        return false;
    }
    if (audio::content::Resolve(sound, catalog, PREVIEW_ROUTING, descriptor, diagnostic) != content::Status::Ok)
    {
        outReason = QStringLiteral("Repair %1 in %2 or select another stinger.")
                        .arg(QString::fromUtf8(diagnostic.Field), Name(id.View()));
        return false;
    }
    if (descriptor.Looping == true)
    {
        outReason = QStringLiteral("Disable looping on %1 or choose a one-shot stinger.").arg(Name(id.View()));
        return false;
    }
    for (usize i = 0; i < sound.VariationCount; ++i)
    {
        audio::SourceInfo info;
        if (InspectScoreSource(root, catalog, sound.Variations[i], info, outReason) == false)
        {
            return false;
        }
    }
    return true;
}
bool PrepareScore(std::string_view root,
                  const QByteArray& json,
                  std::string_view existingPath,
                  content::Bytes& outBytes,
                  QString& outReason)
{
    audio::content::MusicScore score;
    content::Diagnostic diagnostic;
    if (audio::content::ReadMusicScore(View(json), score, diagnostic) != content::Status::Ok)
    {
        outReason = QStringLiteral("Repair %1 before saving.").arg(QString::fromUtf8(diagnostic.Field));
        return false;
    }
    if (std::ranges::find(PREVIEW_BUSES, score.Bus.View()) == std::end(PREVIEW_BUSES))
    {
        outReason = QStringLiteral("Replace bus %1 with master, sfx or music.").arg(Name(score.Bus.View()));
        return false;
    }
    content::Catalog catalog;
    content::Bytes bytes;
    if (content::ReadFile(root, "catalog.json", content::MAX_DOCUMENT_BYTES, bytes) != content::Status::Ok ||
        catalog.Read(bytes.String(), diagnostic) != content::Status::Ok)
    {
        outReason = QStringLiteral("Restore catalog.json before saving the score.");
        return false;
    }
    const content::Resource* entryOrNull = catalog.Find(score.Id.View());
    if (existingPath.empty() == true ? entryOrNull != nullptr
                                     : (entryOrNull == nullptr || entryOrNull->Type != content::Kind::Music ||
                                        entryOrNull->Path.View() != existingPath))
    {
        outReason =
            QStringLiteral("Check the catalog entry for %1 and refresh the project.").arg(Name(score.Id.View()));
        return false;
    }
    for (usize i = 0; i < score.SectionCount; ++i)
    {
        const audio::content::MusicSection& section = score.Sections[i];
        audio::SourceInfo first;
        for (usize j = 0; j < section.LayerCount; ++j)
        {
            const content::ResourceId& source = section.Layers[j].Source;
            audio::SourceInfo info;
            if (InspectScoreSource(root, catalog, source, info, outReason) == false)
            {
                return false;
            }
            if (section.LoopEnd > info.Frames)
            {
                outReason = QStringLiteral("Set the loop end in %1 to at most %2 frames or extend %3.")
                                .arg(Name(section.Id.View()))
                                .arg(info.Frames)
                                .arg(Name(source.View()));
                return false;
            }
            if (j != 0 && audio::content::AreMusicLayersAligned(first, info) == false)
            {
                outReason =
                    QStringLiteral("Match %1 to %2 in %3. Export %4 frames at %5 Hz with %6 channels.")
                        .arg(Name(source.View()), Name(section.Layers[0].Source.View()), Name(section.Id.View()))
                        .arg(first.Frames)
                        .arg(first.SampleRate)
                        .arg(first.Channels);
                return false;
            }
            first = info;
        }
    }
    for (usize i = 0; i < score.StingerCount; ++i)
    {
        if (ValidateStinger(root, catalog, score.Stingers[i].Sound, outReason) == false)
        {
            return false;
        }
    }
    if (outBytes.Resize(static_cast<usize>(json.size())) == false)
    {
        outReason = QStringLiteral("Free memory and retry saving the score.");
        return false;
    }
    for (usize i = 0; i < outBytes.Data().size(); ++i)
    {
        outBytes.Data()[i] = static_cast<uint8>(json.constData()[i]);
    }
    return true;
}
} // namespace
AudioWorkspace::AudioWorkspace(QWidget* parent) : QWidget(parent)
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(design::SPACING_MEDIUM,
                               design::SPACING_MEDIUM,
                               design::SPACING_MEDIUM,
                               design::SPACING_MEDIUM);
    layout->setSpacing(design::SPACING_SMALL);
    // The commands wrap onto a second row in a narrow window instead of widening the whole tab.
    QWidget* actionRow = new QWidget(this);
    FlowLayout* actions = new FlowLayout(actionRow, design::SPACING_SMALL);
    actions->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(actionRow);
    // The list takes the tab's height beside the form, so more than a handful of resources show at once; a narrow
    // window stacks them (see arrangeSplitter).
    mSplitter = new QSplitter(Qt::Horizontal, this);
    mSplitter->setObjectName(QStringLiteral("audio-splitter"));
    mSplitter->setChildrenCollapsible(false);
    layout->addWidget(mSplitter, 1);
    List_ = new QListWidget(mSplitter);
    ConfigureItemSelection(*List_);
    List_->setObjectName(QStringLiteral("audio-resources"));
    List_->setMinimumWidth(fontMetrics().averageCharWidth() * LIST_MINIMUM_CHARACTERS);
    // An ID too long for the list shortens in the middle, keeping its kind and its name, and shows whole in its
    // tooltip.
    List_->setTextElideMode(Qt::ElideMiddle);
    List_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    mDetail = new QStackedWidget(mSplitter);
    mDetail->setObjectName(QStringLiteral("audio-detail"));
    mSplitter->addWidget(List_);
    mSplitter->addWidget(mDetail);
    // With nothing open the form would be a column of blank fields, so a state view takes its place and says what
    // to do (the same pattern as the Scripts tab with no script).
    QWidget* emptyPage = new QWidget(mDetail);
    emptyPage->setObjectName(QStringLiteral("audio-empty-page"));
    QVBoxLayout* emptyPageLayout = new QVBoxLayout(emptyPage);
    emptyPageLayout->setContentsMargins(design::SPACING_SMALL,
                                        design::SPACING_EXTRA_LARGE,
                                        design::SPACING_SMALL,
                                        design::SPACING_SMALL);
    mEmptyState = new StateView(emptyPage);
    mEmptyState->setObjectName(QStringLiteral("audio-empty-state"));
    // In a row, not aligned, so the wrapped text gets the height it needs at the pane's width.
    QHBoxLayout* emptyStateRow = new QHBoxLayout;
    emptyStateRow->addStretch();
    emptyStateRow->addWidget(mEmptyState, 1);
    emptyStateRow->addStretch();
    emptyPageLayout->addLayout(emptyStateRow);
    emptyPageLayout->addStretch();
    mDetail->insertWidget(EMPTY_PAGE, emptyPage);
    // The form scrolls on its own, so a short window never pushes the list or the commands out of view.
    QScrollArea* formScroll = new QScrollArea(mDetail);
    formScroll->setObjectName(QStringLiteral("audio-form-scroll"));
    formScroll->setWidgetResizable(true);
    formScroll->setFrameShape(QFrame::NoFrame);
    QWidget* formPage = new QWidget(formScroll);
    QHBoxLayout* formPageLayout = new QHBoxLayout(formPage);
    formPageLayout->setContentsMargins(design::SPACING_SMALL, 0, design::SPACING_SMALL, design::SPACING_SMALL);
    // The labels share one column and the fields take the rest of the pane's width, up to a readable maximum.
    SettingsColumn* column = new SettingsColumn(formPage);
    column->setObjectName(QStringLiteral("audio-form-column"));
    formPageLayout->addWidget(column, 1);
    formPageLayout->addStretch();
    QVBoxLayout* columnLayout = new QVBoxLayout(column);
    columnLayout->setContentsMargins(0, 0, 0, 0);
    columnLayout->setSpacing(design::SPACING_SMALL);
    formScroll->setWidget(formPage);
    mDetail->insertWidget(FORM_PAGE, formScroll);
    const auto button = [&](const QString& name, auto action) {
        auto* b = new QPushButton(name, this);
        actions->addWidget(b);
        connect(b, &QPushButton::clicked, this, action);
    };
    button(QStringLiteral("Import audio"), [this]() { Import(); });
    button(QStringLiteral("New sound"), [this]() { createDefinition(false); });
    button(QStringLiteral("New music"), [this]() { createDefinition(true); });
    button(QStringLiteral("New score"), [this]() { createDefinition(true, true); });
    button(QStringLiteral("Save audio"), [this]() { Save(); });
    button(QStringLiteral("Reload"), [this]() {
        if (ConfirmDiscard())
        {
            Reload();
        }
    });
    auto* form = new QFormLayout;
    columnLayout->addLayout(form);
    mId = new QLineEdit(this);
    mId->setReadOnly(true);
    mId->setObjectName(QStringLiteral("audio-id"));
    mBus = new QLineEdit(this);
    mBus->setObjectName(QStringLiteral("audio-bus"));
    mGroup = new QLineEdit(this);
    mSources = new QLineEdit(this);
    mSources->setObjectName(QStringLiteral("audio-sources"));
    mLoopBegin = new QLineEdit(this);
    mLoopEnd = new QLineEdit(this);
    mPriority = new QSpinBox(this);
    mPriority->setRange(audio::PRIORITY_MIN, audio::PRIORITY_MAX);
    mCooldown = new QSpinBox(this);
    mCooldown->setRange(0, static_cast<int32>(audio::content::MAX_COOLDOWN_MILLISECONDS));
    mGain = new GainSpinBox(this);
    mGain->setObjectName(QStringLiteral("audio-gain"));
    mGain->setRange(0, 1);
    mGain->setDecimals(GAIN_DECIMALS);
    mRate = new QDoubleSpinBox(this);
    mRate->setRange(static_cast<float64>(audio::RATE_MIN), static_cast<float64>(audio::RATE_MAX));
    mMinimumDistance = new QDoubleSpinBox(this);
    mMaximumDistance = new QDoubleSpinBox(this);
    mMinimumDistance->setRange(0, MAXIMUM_DISTANCE_INPUT);
    mMaximumDistance->setRange(0, MAXIMUM_DISTANCE_INPUT);
    mLoop = new QCheckBox(this);
    mSpatial = new QCheckBox(this);
    mSuppress = new QCheckBox(this);
    form->addRow(QStringLiteral("Resource ID"), mId);
    form->addRow(QStringLiteral("Bus"), mBus);
    form->addRow(QStringLiteral("Group"), mGroup);
    mSources->setPlaceholderText(QStringLiteral("Comma separated, such as source/a, source/b"));
    mSources->setToolTip(QStringLiteral("Resource IDs of the imported audio sources, separated by commas."));
    form->addRow(QStringLiteral("Source IDs"), mSources);
    form->addRow(QStringLiteral("Priority"), mPriority);
    form->addRow(QStringLiteral("Gain"), mGain);
    form->addRow(QStringLiteral("Rate"), mRate);
    form->addRow(QStringLiteral("Point source"), mSpatial);
    form->addRow(QStringLiteral("Minimum distance"), mMinimumDistance);
    form->addRow(QStringLiteral("Maximum distance"), mMaximumDistance);
    form->addRow(QStringLiteral("Loop"), mLoop);
    mLoopBegin->setToolTip(QStringLiteral("Source frame where the loop begins."));
    mLoopEnd->setToolTip(QStringLiteral("Source frame where the loop ends."));
    form->addRow(QStringLiteral("Loop begin frame"), mLoopBegin);
    form->addRow(QStringLiteral("Loop end frame"), mLoopEnd);
    form->addRow(QStringLiteral("Cooldown ms"), mCooldown);
    form->addRow(QStringLiteral("Suppress while active"), mSuppress);
    column->ShareLabelColumn(*form);
    Wave_ = new Wave(this);
    static_cast<Wave*>(Wave_)->Begin = mLoopBegin;
    static_cast<Wave*>(Wave_)->End = mLoopEnd;
    columnLayout->addWidget(Wave_);
    auto* playback = new QHBoxLayout;
    columnLayout->addLayout(playback);
    auto* play = new QPushButton(QStringLiteral("Play draft"), this);
    auto* stop = new QPushButton(QStringLiteral("Stop"), this);
#if defined(Q_OS_WASM)
    play->setEnabled(false);
    stop->setEnabled(false);
    play->setToolTip(
        QStringLiteral("Audio playback requires a browser audio-device backend. Download to preview on desktop."));
#endif
    playback->addWidget(play);
    playback->addWidget(stop);
    playback->addStretch();
    columnLayout->addStretch();
    Message_ = new QLabel(QStringLiteral("Open a project to browse its content/catalog.json."), this);
    Message_->setObjectName(QStringLiteral("audio-message"));
    Message_->setWordWrap(true);
    layout->addWidget(Message_);
    Preview_ = new AudioPreview(this);
    QScrollArea* scoreScroll = new QScrollArea(mDetail);
    scoreScroll->setWidgetResizable(true);
    scoreScroll->setFrameShape(QFrame::NoFrame);
    mScore = new ScoreEditor(Preview_, scoreScroll);
    scoreScroll->setWidget(mScore);
    mDetail->insertWidget(SCORE_PAGE, scoreScroll);
    connect(mScore, &ScoreEditor::Changed, this, [this](bool isDirty) {
        if (mIsScore == true)
        {
            Dirty_ = isDirty;
            Q_EMIT DocumentChanged();
        }
    });
    connect(Preview_, &AudioPreview::Message, Message_, &QLabel::setText, Qt::QueuedConnection);
    connect(
        Preview_,
        &AudioPreview::Waveform,
        this,
        [this](const QString& root, const QVector<float32>& peaks, uint64 frames) {
            if (root != Root_)
            {
                return;
            }
            static_cast<Wave*>(Wave_)->Frames = frames;
            static_cast<Wave*>(Wave_)->Peaks = peaks;
            Wave_->update();
        },
        Qt::QueuedConnection);
    auto* meterLabel = new QLabel(QStringLiteral("Output peak: —"), this);
    layout->addWidget(meterLabel);
    connect(Preview_, &AudioPreview::Meter, this, [meterLabel](float32 peak, uint64 starvations) {
        meterLabel->setText(QStringLiteral("Output peak: %1 · stream starvations: %2")
                                .arg(static_cast<float64>(peak), 0, 'f', 3)
                                .arg(starvations));
    });
    connect(Preview_, &AudioPreview::Imported, this, [this](const QString& root) {
        if (root == Root_ && Dirty_ == false)
        {
            Reload();
        }
    });
    connect(List_, &QListWidget::itemActivated, this, [this]() { Open(); });
    connect(List_, &QListWidget::currentItemChanged, this, [this]() { refreshDetail(); });
    connect(play, &QPushButton::clicked, this, [this]() { Play(); });
    connect(stop, &QPushButton::clicked, Preview_, &AudioPreview::Stop);
    for (QLineEdit* edit : {mBus, mGroup, mSources, mLoopBegin, mLoopEnd})
    {
        connect(edit, &QLineEdit::textEdited, this, [this]() { Edit(); });
    }
    for (QDoubleSpinBox* spin : {mGain, mRate, mMinimumDistance, mMaximumDistance})
    {
        connect(spin, &QDoubleSpinBox::valueChanged, this, [this]() { Edit(); });
    }
    for (QSpinBox* spin : {mPriority, mCooldown})
    {
        connect(spin, &QSpinBox::valueChanged, this, [this]() { Edit(); });
    }
    for (QCheckBox* check : {mLoop, mSpatial, mSuppress})
    {
        connect(check, &QCheckBox::toggled, this, [this]() { Edit(); });
    }
    Render();
}
void AudioWorkspace::SetRoot(const QString& root)
{
    if (Root_ == root)
    {
        return;
    }
    if (ConfirmDiscard() == false)
    {
        return;
    }
    StopPreview();
    Root_ = root;
    Catalog_ = ludus::content::Catalog{};
    Sound_ = {};
    Music_ = {};
    HasDocument_ = false;
    mIsScore = false;
    Dirty_ = false;
    Reload();
    Render();
}
void AudioWorkspace::Reload()
{
    List_->clear();
    if (Root_.isEmpty())
    {
        Message_->setText(QStringLiteral("Open a project to browse audio content."));
        refreshDetail();
        return;
    }
    ludus::content::Bytes bytes;
    ludus::content::Diagnostic diagnostic;
    const auto root = Root_.toUtf8();
    const auto status = ludus::content::ReadFile(View(root), "catalog.json", ludus::content::MAX_DOCUMENT_BYTES, bytes);
    if (status != ludus::content::Status::Ok || Catalog_.Read(bytes.String(), diagnostic) != ludus::content::Status::Ok)
    {
        Message_->setText(
            QStringLiteral("Content catalog missing or invalid. Import creates a new catalog only when none exists."));
        refreshDetail();
        return;
    }
    for (const auto& item : Catalog_.Entries())
    {
        QListWidgetItem* row = new QListWidgetItem(Name(item.Id.View()), List_);
        row->setToolTip(row->text());
    }
    Message_->setText(QStringLiteral("Activate a sound or music resource to edit."));
    if (HasDocument_)
    {
        const auto id = IsMusic_ ? Music_.Id.View() : Sound_.Id.View();
        for (int i = 0; i < List_->count(); ++i)
        {
            if (List_->item(i)->text() == Name(id))
            {
                List_->setCurrentRow(i);
                Open();
                break;
            }
        }
    }
    // The form or the empty state that matches what is open and listed, also when the open resource is gone.
    refreshDetail();
}
void AudioWorkspace::RefreshCatalog()
{
    if (Dirty_ == false)
    {
        Reload();
    }
}
bool AudioWorkspace::OpenResource(const QString& id)
{
    if (ConfirmDiscard() == false)
    {
        return false;
    }
    Reload();
    for (int row = 0; row < List_->count(); ++row)
    {
        if (List_->item(row)->text() == id)
        {
            List_->setCurrentRow(row);
            Open();
            return HasDocument_ && mId->text() == id;
        }
    }
    return false;
}
bool AudioWorkspace::ConfirmDiscard()
{
    if (Dirty_ == false)
    {
        return true;
    }
    const auto result = QMessageBox::question(this,
                                              QStringLiteral("Audio changes"),
                                              QStringLiteral("Save audio changes before continuing?"),
                                              QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
    if (result == QMessageBox::Save)
    {
        Save();
        return Dirty_ == false;
    }
    if (result == QMessageBox::Discard)
    {
        Dirty_ = false;
        if (mIsScore == true)
        {
            mScore->Discard();
        }
        Render();
        return true;
    }
    return false;
}
void AudioWorkspace::Open()
{
    if (List_->currentItem() == nullptr || ConfirmDiscard() == false)
    {
        return;
    }
    const auto id = List_->currentItem()->text().toUtf8();
    const auto* entry = Catalog_.Find(View(id));
    if (entry == nullptr || entry->Type == ludus::content::Kind::AudioSource)
    {
        Message_->setText(QStringLiteral("Create a sound or music definition referencing this source."));
        return;
    }
    if (entry->Type != ludus::content::Kind::Sound && entry->Type != ludus::content::Kind::Music)
    {
        Message_->setText(QStringLiteral("This resource is not a sound or music definition."));
        return;
    }
    ludus::content::Bytes bytes;
    ludus::content::Diagnostic diagnostic;
    const auto root = Root_.toUtf8();
    if (ludus::content::ReadFile(View(root), entry->Path.View(), ludus::content::MAX_DOCUMENT_BYTES, bytes) !=
        ludus::content::Status::Ok)
    {
        Message_->setText(QStringLiteral("Cannot read audio definition."));
        return;
    }
    audio::content::Sound sound;
    audio::content::Music music;
    const bool isMusic = entry->Type == ludus::content::Kind::Music;
    const bool isScore = isMusic == true && audio::content::IsDynamicMusicDocument(bytes.String()) == true;
    content::Status status = content::Status::Invalid;
    if (isScore == true)
    {
        audio::content::MusicScore score;
        status = audio::content::ReadMusicScore(bytes.String(), score, diagnostic);
        music.Id = score.Id;
    }
    else
    {
        status = isMusic == true ? audio::content::ReadMusic(bytes.String(), music, diagnostic)
                                 : audio::content::ReadSound(bytes.String(), sound, diagnostic);
    }
    if (status != ludus::content::Status::Ok || (isMusic ? music.Id.View() : sound.Id.View()) != entry->Id.View())
    {
        Message_->setText(QStringLiteral("Invalid definition: ") + QString::fromUtf8(diagnostic.Field));
        return;
    }
    StopPreview();
    Sound_ = sound;
    Music_ = music;
    IsMusic_ = isMusic;
    mIsScore = isScore;
    Path_ = Name(entry->Path.View());
    Digest_ = ludus::content::Hash(bytes.Data());
    Dirty_ = false;
    HasDocument_ = true;
    if (mIsScore == true)
    {
        mScore->Open(Root_, QByteArray(bytes.String().data(), static_cast<qsizetype>(bytes.String().size())));
        Message_->setText(QStringLiteral("Dynamic score. Save audio writes the authored revision."));
    }
    Render();
}
void AudioWorkspace::Render()
{
    Rendering_ = true;
    const auto& region = IsMusic_ ? Music_.Region : Sound_.Region;
    mId->setText(Name(IsMusic_ ? Music_.Id.View() : Sound_.Id.View()));
    mBus->setText(Name(IsMusic_ ? Music_.Bus.View() : Sound_.Bus.View()));
    mGroup->setText(Name(Sound_.Group.View()));
    QStringList sources;
    if (IsMusic_)
    {
        sources.append(Name(Music_.Source.View()));
    }
    else
    {
        for (usize i = 0; i < Sound_.VariationCount; ++i)
        {
            sources.append(Name(Sound_.Variations[i].View()));
        }
    }
    mSources->setText(sources.join(QStringLiteral(", ")));
    mPriority->setValue(IsMusic_ ? Music_.Priority : Sound_.Priority);
    mGain->setValue(static_cast<float64>(IsMusic_ ? Music_.Gain : Sound_.Gain));
    mRate->setValue(static_cast<float64>(Sound_.Rate));
    mMinimumDistance->setValue(static_cast<float64>(Sound_.MinDistance));
    mMaximumDistance->setValue(static_cast<float64>(Sound_.MaxDistance));
    mSpatial->setChecked(Sound_.Positional);
    mSuppress->setChecked(Sound_.SuppressWhileActive);
    mCooldown->setValue(static_cast<int>(Sound_.CooldownMs));
    mLoop->setChecked(region.Enabled);
    mLoopBegin->setText(QString::number(region.Begin));
    mLoopEnd->setText(QString::number(region.End));
    for (QWidget* widget : std::initializer_list<QWidget*>{mGroup,
                                                           mRate,
                                                           mMinimumDistance,
                                                           mMaximumDistance,
                                                           mSpatial,
                                                           mSuppress,
                                                           mCooldown})
    {
        widget->setEnabled(IsMusic_ == false && HasDocument_);
    }
    for (QDoubleSpinBox* spin : {mGain, mRate, mMinimumDistance, mMaximumDistance})
    {
        spin->setProperty("displayedValue", spin->value());
    }
    Rendering_ = false;
    refreshDetail();
    Q_EMIT DocumentChanged();
}
void AudioWorkspace::refreshDetail()
{
    const bool hasForm = HasDocument_ == true;
    mDetail->setCurrentIndex(hasForm == false ? EMPTY_PAGE : (mIsScore == true ? SCORE_PAGE : FORM_PAGE));
    // The open resource reads bold in the list, so it is told apart from a row that is only selected or has focus.
    const QString openId = hasForm == true ? Name(IsMusic_ ? Music_.Id.View() : Sound_.Id.View()) : QString();
    for (int row = 0; row < List_->count(); ++row)
    {
        QListWidgetItem* item = List_->item(row);
        const bool isOpen = hasForm == true && item->text() == openId;
        if (item->font().bold() != isOpen)
        {
            QFont font = item->font();
            font.setBold(isOpen);
            item->setFont(font);
        }
    }
    if (hasForm == true)
    {
        return;
    }
    StateViewContent content;
    content.Icon = EditorIcon::Audio;
    if (Root_.isEmpty() == true)
    {
        content.Message = QStringLiteral("No project is open");
        content.Cause = QStringLiteral("Open a project to browse and edit its sounds and music.");
    }
    else if (List_->count() == 0)
    {
        content.Message = QStringLiteral("No audio in this project yet");
        content.Cause = QStringLiteral("Import audio, then create a sound or music resource from it.");
    }
    else
    {
        content.Message = QStringLiteral("No sound or music selected");
        content.Cause =
            QStringLiteral("Select a sound or music resource and press Enter, or double-click it, to edit it here.");
    }
    mEmptyState->SetContent(content);
}
void AudioWorkspace::arrangeSplitter()
{
    const bool isSideBySide = width() >= fontMetrics().averageCharWidth() * AUDIO_SIDE_BY_SIDE_MINIMUM_CHARACTERS;
    const Qt::Orientation orientation = isSideBySide == true ? Qt::Horizontal : Qt::Vertical;
    if (mSplitter->orientation() == orientation && mAreSplitterSizesSet == true)
    {
        return;
    }
    mSplitter->setOrientation(orientation);
    // The list and the form start in these shares of the splitter's length; dragging the handle replaces them.
    const int32 extent = isSideBySide == true ? mSplitter->width() : mSplitter->height();
    if (extent <= 0)
    {
        return;
    }
    const int32 listExtent = isSideBySide == true
                                 ? std::min(fontMetrics().averageCharWidth() * LIST_PREFERRED_CHARACTERS,
                                            extent * LIST_MAXIMUM_SHARE / LIST_SHARE_TOTAL)
                                 : extent * STACKED_LIST_SHARE / (STACKED_LIST_SHARE + STACKED_DETAIL_SHARE);
    mSplitter->setSizes({listExtent, extent - listExtent});
    mAreSplitterSizesSet = true;
}
void AudioWorkspace::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    arrangeSplitter();
}
void AudioWorkspace::Edit()
{
    if (Rendering_ == false && HasDocument_)
    {
        Dirty_ = true;
        Message_->setText(QStringLiteral("Unsaved audio draft."));
        Q_EMIT DocumentChanged();
    }
}
bool AudioWorkspace::ReadDraft(audio::content::Sound& sound, audio::content::Music& music)
{
    if (HasDocument_ == false)
    {
        return false;
    }
    // Read forms through Play's shared draft validation without starting output.
    const QByteArray bus = mBus->text().toUtf8();
    const QByteArray group = mGroup->text().toUtf8();
    sound = Sound_;
    music = Music_;
    bool beginOk = false, endOk = false;
    audio::content::Loop region{mLoop->isChecked(),
                                mLoopBegin->text().toULongLong(&beginOk),
                                mLoopEnd->text().toULongLong(&endOk)};
    if (beginOk == false || endOk == false)
    {
        Message_->setText(QStringLiteral("Loop frames must be unsigned integers."));
        return false;
    }
    if (bus.size() > 128 || group.size() > 128)
    {
        Message_->setText(QStringLiteral("Routing names exceed 128 bytes."));
        return false;
    }
    const QStringList sources = mSources->text().split(QLatin1Char(','));
    for (const auto& source : sources)
    {
        if (source.trimmed().toUtf8().size() > 128)
        {
            Message_->setText(QStringLiteral("Source ID exceeds 128 bytes."));
            return false;
        }
    }
    if (IsMusic_)
    {
        (void)music.Bus.Set(View(bus));
        music.Gain =
            (mGain->value() == mGain->property("displayedValue").toDouble() ? (IsMusic_ ? Music_.Gain : Sound_.Gain)
                                                                            : static_cast<float32>(mGain->value()));
        music.Priority = static_cast<uint8>(mPriority->value());
        music.Region = region;
        (void)music.Source.Set(View(mSources->text().trimmed().toUtf8()));
    }
    else
    {
        if (sources.size() > 16)
        {
            Message_->setText(QStringLiteral("At most 16 variations."));
            return false;
        }
        (void)sound.Bus.Set(View(bus));
        (void)sound.Group.Set(View(group));
        sound.Gain =
            (mGain->value() == mGain->property("displayedValue").toDouble() ? (IsMusic_ ? Music_.Gain : Sound_.Gain)
                                                                            : static_cast<float32>(mGain->value()));
        sound.Rate =
            (mRate->value() == mRate->property("displayedValue").toDouble() ? Sound_.Rate
                                                                            : static_cast<float32>(mRate->value()));
        sound.Priority = static_cast<uint8>(mPriority->value());
        sound.Region = region;
        sound.Positional = mSpatial->isChecked();
        sound.MinDistance = (mMinimumDistance->value() == mMinimumDistance->property("displayedValue").toDouble()
                                 ? Sound_.MinDistance
                                 : static_cast<float32>(mMinimumDistance->value()));
        sound.MaxDistance = (mMaximumDistance->value() == mMaximumDistance->property("displayedValue").toDouble()
                                 ? Sound_.MaxDistance
                                 : static_cast<float32>(mMaximumDistance->value()));
        sound.CooldownMs = static_cast<uint32>(mCooldown->value());
        sound.SuppressWhileActive = mSuppress->isChecked();
        sound.VariationCount = static_cast<usize>(sources.size());
        for (qsizetype i = 0; i < sources.size(); ++i)
        {
            (void)sound.Variations[i].Set(View(sources[i].trimmed().toUtf8()));
        }
    }
    ludus::content::Bytes bytes;
    auto status = IsMusic_ ? audio::content::WriteMusic(music, bytes) : audio::content::WriteSound(sound, bytes);
    if (status != ludus::content::Status::Ok)
    {
        Message_->setText(QStringLiteral("Draft failed validation."));
        return false;
    }
    ludus::content::Diagnostic diagnostic;
    uint32 musicBus = 0;
    audio::app::EventDescriptor descriptor;
    status = IsMusic_ ? audio::content::ValidateMusic(music, Catalog_, PREVIEW_ROUTING, musicBus, diagnostic)
                      : audio::content::Resolve(sound, Catalog_, PREVIEW_ROUTING, descriptor, diagnostic);
    if (status != ludus::content::Status::Ok)
    {
        Message_->setText(QStringLiteral("Invalid dependency or preview routing: ") +
                          QString::fromUtf8(diagnostic.Field));
        return false;
    }
    return true;
}
void AudioWorkspace::Save()
{
    if (mIsScore == true)
    {
        const QByteArray json = mScore->Document();
        const QByteArray root = Root_.toUtf8();
        const QByteArray path = Path_.toUtf8();
        content::Bytes bytes;
        QString reason;
        if (PrepareScore(View(root), json, View(path), bytes, reason) == false)
        {
            Message_->setText(reason);
            return;
        }
        if (content::SaveFile(View(root), View(path), bytes.Data(), &Digest_) != content::Status::Ok)
        {
            Message_->setText(
                QStringLiteral("Save failed. Check permissions and external changes before retrying. Draft retained."));
            return;
        }
        Digest_ = content::Hash(bytes.Data());
        mScore->MarkSaved();
        Message_->setText(QStringLiteral("Score saved. Playback and audition alternatives stay local."));
#if defined(Q_OS_WASM)
        MarkBrowserEdited();
#endif
        return;
    }
    audio::content::Sound sound;
    audio::content::Music music;
    if (ReadDraft(sound, music) == false)
    {
        return;
    }
    ludus::content::Bytes bytes;
    auto status = IsMusic_ ? audio::content::WriteMusic(music, bytes) : audio::content::WriteSound(sound, bytes);
    if (status != ludus::content::Status::Ok)
    {
        return;
    }
    const auto root = Root_.toUtf8(), path = Path_.toUtf8();
    status = ludus::content::SaveFile(View(root), View(path), bytes.Data(), &Digest_);
    if (status != ludus::content::Status::Ok)
    {
        Message_->setText(QStringLiteral("Save failed or file changed externally; draft retained."));
        return;
    }
    Sound_ = sound;
    Music_ = music;
    Digest_ = ludus::content::Hash(bytes.Data());
    Dirty_ = false;
    Message_->setText(QStringLiteral("Audio saved."));
#if defined(Q_OS_WASM)
    MarkBrowserEdited();
#endif
    Q_EMIT DocumentChanged();
}
void AudioWorkspace::Play()
{
    audio::content::Sound sound;
    audio::content::Music music;
    if (ReadDraft(sound, music) == false)
    {
        return;
    }
    if (IsMusic_)
    {
        Preview_->Play(Root_, music);
    }
    else
    {
        Preview_->Play(Root_, sound);
    }
}
void AudioWorkspace::StopPreview()
{
    if (mIsScore == true)
    {
        mScore->Stop();
        return;
    }
    Preview_->Stop();
}
void AudioWorkspace::ShutdownPreview()
{
    Preview_->Shutdown();
}
bool AudioWorkspace::PreviewFinished() const noexcept
{
    return Preview_->Finished();
}

void ludus::editor::AudioWorkspace::Import()
{
    if (Root_.isEmpty() == false)
    {
        Q_EMIT ImportRequested();
    }
}
void ludus::editor::AudioWorkspace::createDefinition(bool isMusic, bool isScore)
{
    if (Root_.isEmpty() || ConfirmDiscard() == false)
    {
        return;
    }
    bool ok = false;
    const QByteArray id =
        QInputDialog::getText(this,
                              QStringLiteral("Audio ID"),
                              QStringLiteral("New logical resource ID"),
                              QLineEdit::Normal,
                              isMusic == true ? QStringLiteral("music/theme") : QStringLiteral("sound/impact"),
                              &ok)
            .toUtf8();
    if (ok == false)
    {
        return;
    }
    if (ludus::content::ValidId(View(id)) == false || Catalog_.Find(View(id)) != nullptr)
    {
        Message_->setText(QStringLiteral("Invalid or duplicate ID."));
        return;
    }
    ludus::content::ResourceId source;
    if (List_->currentItem() != nullptr)
    {
        const auto selected = List_->currentItem()->text().toUtf8();
        const auto* item = Catalog_.Find(View(selected));
        if (item != nullptr && item->Type == ludus::content::Kind::AudioSource)
        {
            source = item->Id;
        }
    }
    if (source.View().empty())
    {
        Message_->setText(QStringLiteral("Select an imported source first."));
        return;
    }
    audio::content::Sound sound;
    audio::content::Music definition;
    (void)sound.Id.Set(View(id));
    (void)definition.Id.Set(View(id));
    (void)sound.Bus.Set("sfx");
    (void)sound.Group.Set("default");
    sound.Variations[0] = source;
    sound.VariationCount = 1;
    (void)definition.Bus.Set("music");
    definition.Source = source;
    ludus::content::Bytes bytes;
    content::Status status = content::Status::Invalid;
    if (isScore == true)
    {
        const int32 end = QInputDialog::getInt(this,
                                               QStringLiteral("New score"),
                                               QStringLiteral("Loop end in source frames"),
                                               audio::DEFAULT_SAMPLE_RATE,
                                               1,
                                               MAX_LOOP_INPUT,
                                               1,
                                               &ok);
        if (ok == false)
        {
            return;
        }
        const QByteArray json = ScoreEditor::MakeScore(id, Name(source.View()), end);
        QString reason;
        if (PrepareScore(View(Root_.toUtf8()), json, {}, bytes, reason) == false)
        {
            Message_->setText(reason);
            return;
        }
        status = content::Status::Ok;
    }
    else
    {
        status =
            isMusic == true ? audio::content::WriteMusic(definition, bytes) : audio::content::WriteSound(sound, bytes);
    }
    const auto path = QStringLiteral("definitions/") + QString::fromUtf8(id) + QStringLiteral(".json");
    const auto pathBytes = path.toUtf8(), rootBytes = Root_.toUtf8();
    ludus::content::Resource resource;
    (void)resource.Id.Set(View(id));
    (void)resource.Path.Set(View(pathBytes));
    resource.Type = isMusic == true ? ludus::content::Kind::Music : ludus::content::Kind::Sound;
    ludus::content::Bytes oldCatalog;
    ludus::content::Catalog candidate;
    ludus::content::Diagnostic diagnostic;
    if (status != ludus::content::Status::Ok ||
        ludus::content::ReadFile(View(rootBytes), "catalog.json", ludus::content::MAX_DOCUMENT_BYTES, oldCatalog) !=
            ludus::content::Status::Ok ||
        candidate.Read(oldCatalog.String(), diagnostic) != ludus::content::Status::Ok ||
        candidate.Put(resource) != ludus::content::Status::Ok)
    {
        Message_->setText(QStringLiteral("Cannot create definition."));
        return;
    }
    ludus::content::Bytes catalogBytes;
    if (candidate.Write(catalogBytes) != ludus::content::Status::Ok ||
        QDir().mkpath(QFileInfo(Root_ + QLatin1Char('/') + path).path()) == false ||
        ludus::content::SaveFile(View(rootBytes), View(pathBytes), bytes.Data(), nullptr) != ludus::content::Status::Ok)
    {
        Message_->setText(QStringLiteral("Cannot save new definition."));
        return;
    }
    const auto digest = ludus::content::Hash(oldCatalog.Data());
    if (ludus::content::SaveFile(View(rootBytes), "catalog.json", catalogBytes.Data(), &digest) !=
        ludus::content::Status::Ok)
    {
        Message_->setText(QStringLiteral("Catalog changed; definition left unregistered."));
        return;
    }
    Catalog_ = ludus::foundation::Move(candidate);
    Sound_ = sound;
    Music_ = definition;
    StopPreview();
    IsMusic_ = isMusic;
    mIsScore = false;
    HasDocument_ = true;
    Dirty_ = false;
    Path_ = path;
    Digest_ = ludus::content::Hash(bytes.Data());
#if defined(Q_OS_WASM)
    MarkBrowserEdited();
#endif
    Reload();
    Render();
}

} // namespace ludus::editor

void ludus::editor::AudioWorkspace::ResetPreview()
{
    (void)Preview_->Reset();
}

void ludus::editor::AudioWorkspace::PromptCreateDefinition(bool isMusic)
{
    createDefinition(isMusic);
}
