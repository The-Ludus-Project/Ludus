#include "internal/world_ambience_dialog.h"

#include "design_tokens.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/base/types.h>

#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QSpinBox>

#include <cmath>

namespace ludus::editor
{
namespace
{
using namespace foundation;

/// Decimal places the gain field shows when the saved gain needs no more.
constexpr int32 COMPACT_GAIN_DECIMALS = 2;
/// Decimal places the gain field shows when the saved gain has finer precision than two decimals.
constexpr int32 PRECISE_GAIN_DECIMALS = 4;
/// Arrow-key and button step of the gain field.
constexpr float64 GAIN_STEP = 0.05;
/// Smallest dialog width, in multiples of the page spacing token, so music IDs stay readable.
constexpr int32 MINIMUM_WIDTH_PAGES = 12;
/// Picker row that stands for an empty Music ID.
constexpr int32 SILENCE_INDEX = 0;
/// Role holding the Music ID behind a picker row; the silence row holds an empty string.
constexpr int32 MUSIC_ID_ROLE = Qt::UserRole;
/// Tolerance for treating a saved gain as exactly representable with two decimals.
constexpr float64 COMPACT_GAIN_TOLERANCE = 1e-6;
/// Hundredths per unit, the scale of two-decimal rounding.
constexpr float64 HUNDREDTHS_PER_UNIT = 100.0;

/// True when showing `gain` with two decimals displays the same value.
[[nodiscard]] bool HasCompactGainPrecision(float64 gain)
{
    const float64 scaled = gain * HUNDREDTHS_PER_UNIT;
    return std::abs(scaled - std::round(scaled)) < COMPACT_GAIN_TOLERANCE;
}
} // namespace

WorldAmbienceDialog::WorldAmbienceDialog(const QJsonObject& binding, const QStringList& musicIds, QWidget* parentOrNull)
    : QDialog(parentOrNull), mBinding(binding)
{
    setObjectName(QStringLiteral("worldAmbienceDialog"));
    setWindowTitle(QStringLiteral("World Ambience"));
    setMinimumWidth(design::SPACING_PAGE * MINIMUM_WIDTH_PAGES);

    QFormLayout* layout = new QFormLayout(this);
    layout->setContentsMargins(design::SPACING_LARGE,
                               design::SPACING_LARGE,
                               design::SPACING_LARGE,
                               design::SPACING_LARGE);
    layout->setHorizontalSpacing(design::SPACING_MEDIUM);
    layout->setVerticalSpacing(design::SPACING_SMALL);
    layout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    QLabel* help = new QLabel(QStringLiteral("Choose a looping stereo music ID saved in Audio content, or type one. "
                                             "Choose None (silence) for no ambience."),
                              this);
    help->setWordWrap(true);
    layout->addRow(help);

    const QString currentId = binding.value(QStringLiteral("cue")).toString();
    mMusicOrNull = new QComboBox(this);
    mMusicOrNull->setObjectName(QStringLiteral("worldAmbienceMusicId"));
    mMusicOrNull->setAccessibleName(QStringLiteral("Music ID"));
    mMusicOrNull->setEditable(true);
    mMusicOrNull->setInsertPolicy(QComboBox::NoInsert);
    mMusicOrNull->addItem(QStringLiteral("None (silence)"), QString());
    for (const QString& id : musicIds)
    {
        if (id.isEmpty() == false && mMusicOrNull->findData(id, MUSIC_ID_ROLE) < 0)
        {
            mMusicOrNull->addItem(id, id);
        }
    }
    // Keep a saved ID that is no longer in Audio content, so opening and confirming never drops it.
    if (currentId.isEmpty() == false && mMusicOrNull->findData(currentId, MUSIC_ID_ROLE) < 0)
    {
        mMusicOrNull->addItem(currentId, currentId);
    }
    mMusicOrNull->lineEdit()->setPlaceholderText(QStringLiteral("music/…"));
    layout->addRow(QStringLiteral("Music ID"), mMusicOrNull);
    SetMusicId(currentId);

    mGainOrNull = new QDoubleSpinBox(this);
    mGainOrNull->setObjectName(QStringLiteral("worldAmbienceGain"));
    mGainOrNull->setRange(0, 1);
    const float64 savedGain = binding.value(QStringLiteral("gain")).toDouble(1);
    mGainOrNull->setDecimals(HasCompactGainPrecision(savedGain) == true ? COMPACT_GAIN_DECIMALS
                                                                        : PRECISE_GAIN_DECIMALS);
    mGainOrNull->setSingleStep(GAIN_STEP);
    mGainOrNull->setValue(savedGain);
    mInitialGain = mGainOrNull->value();
    layout->addRow(QStringLiteral("Gain multiplier"), mGainOrNull);

    mFadeOrNull = new QSpinBox(this);
    mFadeOrNull->setObjectName(QStringLiteral("worldAmbienceFade"));
    mFadeOrNull->setRange(0, content::scene_format::MAX_AMBIENCE_FADE_MILLISECONDS);
    mFadeOrNull->setValue(binding.value(QStringLiteral("fadeMilliseconds")).toInt());
    mFadeOrNull->setSuffix(QStringLiteral(" ms"));
    layout->addRow(QStringLiteral("Fade in"), mFadeOrNull);

    mScopeOrNull = new QComboBox(this);
    mScopeOrNull->setObjectName(QStringLiteral("worldAmbienceScope"));
    mScopeOrNull->setAccessibleName(QStringLiteral("Playback scope"));
    mScopeOrNull->addItem(QStringLiteral("This World"));
    mScopeOrNull->addItem(QStringLiteral("Play session"),
                          QString::fromLatin1(content::scene_format::PLAYABLE_AMBIENCE_SESSION));
    mScopeOrNull->setCurrentIndex(binding.value(QStringLiteral("scope")).toString() ==
                                          QLatin1StringView(content::scene_format::PLAYABLE_AMBIENCE_SESSION)
                                      ? 1
                                      : 0);
    layout->addRow(QStringLiteral("Playback scope"), mScopeOrNull);
    QLabel* scopeHelp = new QLabel(QStringLiteral("A Play session loop continues across Worlds and takes the place of "
                                                  "their loops until Stop. Ambience zones still follow each World."),
                                   this);
    scopeHelp->setWordWrap(true);
    layout->addRow(scopeHelp);

    mProblemOrNull = new QLabel(this);
    mProblemOrNull->setObjectName(QStringLiteral("worldAmbienceProblem"));
    mProblemOrNull->setWordWrap(true);
    mProblemOrNull->setTextFormat(Qt::PlainText);
    layout->addRow(mProblemOrNull);

    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    layout->addRow(buttons);
    buttons->setObjectName(QStringLiteral("worldAmbienceButtons"));
    // OK is confirmed by the owner, which validates the World before accepting.
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

QString WorldAmbienceDialog::GetMusicIdAt(int index) const
{
    return mMusicOrNull->itemData(index, MUSIC_ID_ROLE).toString();
}

QString WorldAmbienceDialog::GetMusicId() const
{
    const QString text = mMusicOrNull->currentText();
    const int index = mMusicOrNull->currentIndex();
    // A listed row shows its own text; anything else is typed, and typed text is the ID itself.
    if (index >= 0 && mMusicOrNull->itemText(index) == text)
    {
        return GetMusicIdAt(index);
    }
    if (text == mMusicOrNull->itemText(SILENCE_INDEX))
    {
        return {};
    }
    return text;
}

void WorldAmbienceDialog::SetMusicId(const QString& id)
{
    if (id.isEmpty() == true)
    {
        mMusicOrNull->setCurrentIndex(SILENCE_INDEX);
        return;
    }
    const int index = mMusicOrNull->findData(id, MUSIC_ID_ROLE);
    if (index >= 0)
    {
        mMusicOrNull->setCurrentIndex(index);
        return;
    }
    mMusicOrNull->setCurrentIndex(-1);
    mMusicOrNull->setEditText(id);
}

QJsonObject WorldAmbienceDialog::ApplyTo(const QJsonObject& original) const
{
    QJsonObject candidate = original;
    const QString id = GetMusicId();
    if (id.isEmpty() == true)
    {
        candidate.remove(QStringLiteral("ambience"));
        return candidate;
    }
    QJsonObject binding{{QStringLiteral("cue"), id},
                        {QStringLiteral("gain"),
                         mGainOrNull->value() == mInitialGain ? mBinding.value(QStringLiteral("gain")).toDouble(1)
                                                              : mGainOrNull->value()},
                        {QStringLiteral("fadeMilliseconds"), mFadeOrNull->value()}};
    if (mScopeOrNull->currentData().isValid() == true)
    {
        binding.insert(QStringLiteral("scope"), mScopeOrNull->currentData().toString());
    }
    candidate.insert(QStringLiteral("ambience"), binding);
    return candidate;
}

void WorldAmbienceDialog::ShowProblem(const QString& text)
{
    mProblemOrNull->setText(text);
}
} // namespace ludus::editor
