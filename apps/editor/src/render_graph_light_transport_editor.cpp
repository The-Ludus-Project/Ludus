#include "internal/render_graph_light_transport_editor.h"

#include "internal/graph_properties_layout.h"

#include <ludus/foundation/base/types.h>

#include <QComboBox>
#include <QFormLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QSizePolicy>

namespace ludus::editor
{
using namespace foundation;

RenderGraphLightTransportEditor::RenderGraphLightTransportEditor(const QStringList& configurations,
                                                                 const RenderGraphLightTransport& transport,
                                                                 QWidget* parentOrNull)
    : QWidget(parentOrNull), mRgb(new QComboBox(this)), mWave(new QComboBox(this)), mMessage(new QLabel(this))
{
    setObjectName(QStringLiteral("renderGraphLightTransportEditor"));
    QFormLayout* fields = new QFormLayout(this);
    fields->setRowWrapPolicy(QFormLayout::WrapLongRows);
    fields->setLabelAlignment(Qt::AlignLeft);
    fields->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    fields->setContentsMargins(0, 0, 0, 0);
    mRgb->setObjectName(QStringLiteral("renderGraphRgbMode"));
    mRgb->setAccessibleName(QStringLiteral("RGB render mode configuration"));
    mRgb->setToolTip(QStringLiteral("Configuration the World viewport builds for RGB."));
    mWave->setObjectName(QStringLiteral("renderGraphWaveMode"));
    mWave->setAccessibleName(QStringLiteral("Wave render mode configuration"));
    mWave->setToolTip(QStringLiteral("Configuration the World viewport builds for Wave."));
    for (QComboBox* comboBox : {mRgb, mWave})
    {
        comboBox->addItem(QStringLiteral("None"), QString());
        for (const QString& configuration : configurations)
        {
            comboBox->addItem(configuration, configuration);
        }
    }
    mMessage->setObjectName(QStringLiteral("renderGraphLightTransportMessage"));
    mMessage->setWordWrap(true);
    mMessage->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    fields->addRow(QStringLiteral("RGB"), mRgb);
    fields->addRow(QStringLiteral("Wave"), mWave);
    AddGraphPropertiesHelp(*fields, *mMessage);
    QStringList missing;
    for (const QString& name : {transport.Rgb, transport.Wave})
    {
        if (name.isEmpty() == false && configurations.contains(name) == false)
        {
            missing.append(name);
        }
    }
    if (missing.isEmpty() == false)
    {
        // A stale declaration cannot be shown in the choices; ask for a new one instead.
        showChoice();
        mMessage->setText(QStringLiteral("The render modes name configurations this graph does not have (%1). "
                                         "Choose both again, or choose None to clear them.")
                              .arg(missing.join(QStringLiteral(", "))));
    }
    else
    {
        mChoice = transport;
        showChoice();
    }
    connect(mRgb, &QComboBox::currentIndexChanged, this, [this](int32 index) {
        choose(RenderGraphLightTransportMode::Rgb, mRgb->itemData(index).toString());
    });
    connect(mWave, &QComboBox::currentIndexChanged, this, [this](int32 index) {
        choose(RenderGraphLightTransportMode::Wave, mWave->itemData(index).toString());
    });
}

void RenderGraphLightTransportEditor::Choose(RenderGraphLightTransportMode mode, const QString& configuration)
{
    const QComboBox* comboBox = mode == RenderGraphLightTransportMode::Rgb ? mRgb : mWave;
    if (configuration.isEmpty() == true || comboBox->findData(configuration) >= 0)
    {
        choose(mode, configuration);
    }
}

RenderGraphLightTransport RenderGraphLightTransportEditor::GetChoice() const
{
    return mChoice;
}

void RenderGraphLightTransportEditor::ShowProblem(const QString& message)
{
    mMessage->setText(message);
}

void RenderGraphLightTransportEditor::choose(RenderGraphLightTransportMode mode, const QString& configuration)
{
    mChoice = AssignRenderGraphLightTransport(mChoice, mode, configuration);
    showChoice();
    if (mChoice.IsComplete() == true || mChoice.IsEmpty() == true)
    {
        Q_EMIT LightTransportEdited(mChoice);
    }
}

void RenderGraphLightTransportEditor::showChoice()
{
    {
        const QSignalBlocker rgbBlocker(mRgb);
        const QSignalBlocker waveBlocker(mWave);
        // The first item is None, whose data is an empty name.
        mRgb->setCurrentIndex(mChoice.Rgb.isEmpty() == true ? 0 : mRgb->findData(mChoice.Rgb));
        mWave->setCurrentIndex(mChoice.Wave.isEmpty() == true ? 0 : mWave->findData(mChoice.Wave));
    }
    if (mChoice.IsComplete() == true)
    {
        mMessage->setText(QStringLiteral("The World viewport's Render mode menu switches between these "
                                         "configurations."));
    }
    else if (mChoice.IsEmpty() == true)
    {
        mMessage->setText(QStringLiteral("Choose a configuration for each mode to switch between RGB and Wave "
                                         "from the World viewport's Render mode menu."));
    }
    else
    {
        mMessage->setText(mChoice.Rgb.isEmpty() == true
                              ? QStringLiteral("Choose an RGB configuration as well. Render mode needs both.")
                              : QStringLiteral("Choose a Wave configuration as well. Render mode needs both."));
    }
}
} // namespace ludus::editor
