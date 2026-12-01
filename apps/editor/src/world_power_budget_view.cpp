#include "internal/world_power_budget.h"

#include "design_tokens.h"
#include "internal/reference_capture_window.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/viewport_reference_capture.h"
#include "internal/world_workspace.h"

#include <QByteArray>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
#include <QStringList>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <QtConcurrentRun>

#include <optional>

namespace ludus::editor
{
using namespace foundation;
namespace
{
namespace renderer = graphics::renderer;

constexpr int32 PERCENT_SCALE = 100;
constexpr int32 FLUX_DIGITS = 8;
constexpr int32 PERCENT_DIGITS = 2;
constexpr uint32 SAMPLES_PER_PROBE = 8;
constexpr int32 SERVICE_INTERVAL_MILLISECONDS = 10;
constexpr int32 WORLD_POWER_CONTENT_MAXIMUM_WIDTH = 720;

QString FormatPower(math::Vector3d flux, float64 emitted)
{
    const float64 power = math::Dot(flux, WORLD_POWER_REC709_WEIGHTS);
    const QString value = QString::number(power, 'g', FLUX_DIGITS);
    return emitted > 0 ? QStringLiteral("%1 (%2%)")
                             .arg(value, QString::number(PERCENT_SCALE * power / emitted, 'f', PERCENT_DIGITS))
                       : value;
}

struct PowerReadout final
{
    QLabel* Status;
    QLabel* Emitted;
    QLabel* Absorbed;
    QLabel* Escaped;
    QLabel* Residual;
    std::optional<WorldPowerFlux> Flux;
};

PowerReadout CreatePowerReadout(QGridLayout& inoutTable, QWidget* parent, int32 column)
{
    PowerReadout result{new QLabel(parent),
                        new QLabel(parent),
                        new QLabel(parent),
                        new QLabel(parent),
                        new QLabel(parent),
                        std::nullopt};
    result.Status->setWordWrap(true);
    result.Status->setTextFormat(Qt::PlainText);
    inoutTable.addWidget(result.Emitted, 1, column);
    inoutTable.addWidget(result.Absorbed, 2, column);
    constexpr int32 ESCAPED_ROW = 3;
    constexpr int32 RESIDUAL_ROW = 4;
    constexpr int32 STATUS_ROW = 5;
    inoutTable.addWidget(result.Escaped, ESCAPED_ROW, column);
    inoutTable.addWidget(result.Residual, RESIDUAL_ROW, column);
    inoutTable.addWidget(result.Status, STATUS_ROW, column);
    return result;
}

QString FormatFraction(float64 fraction)
{
    constexpr int32 DIRECT_PERCENT_DIGITS = 1;
    return QStringLiteral("%1%").arg(QString::number(PERCENT_SCALE * fraction, 'f', DIRECT_PERCENT_DIGITS));
}

float64 ComputeResidualFraction(const WorldPowerFlux& flux)
{
    return math::Dot(flux.Emitted - flux.Absorbed - flux.Escaped, WORLD_POWER_REC709_WEIGHTS) /
           math::Dot(flux.Emitted, WORLD_POWER_REC709_WEIGHTS);
}

bool HasLargeResidual(const std::optional<WorldPowerFlux>& flux)
{
    return flux.has_value() == true && math::Abs(ComputeResidualFraction(*flux)) > WORLD_POWER_LARGE_RESIDUAL_FRACTION;
}

QString DescribePowerDiscrepancy(const std::optional<WorldPowerFlux>& flux, const WorldPowerEmitterReport& report)
{
    if (flux.has_value() == false)
    {
        return {};
    }
    const float64 emitted = math::Dot(flux->Emitted, WORLD_POWER_REC709_WEIGHTS);
    const float64 absorption = math::Dot(flux->Absorbed, WORLD_POWER_REC709_WEIGHTS) / emitted;
    const float64 escape = math::Dot(flux->Escaped, WORLD_POWER_REC709_WEIGHTS) / emitted;
    QStringList findings;
    if (ComputeResidualFraction(*flux) < -WORLD_POWER_LARGE_RESIDUAL_FRACTION)
    {
        findings.append(QStringLiteral("account for more power than the World emitted"));
    }
    const bool isAbsorptionUndercounted =
        report.IsAvailable == true && absorption + WORLD_POWER_DIRECT_CHECK_MARGIN < report.DirectAbsorbedFraction;
    const bool isEscapeUndercounted =
        report.IsAvailable == true && escape + WORLD_POWER_DIRECT_CHECK_MARGIN < report.DirectEscapedFraction;
    if (isAbsorptionUndercounted == true && isEscapeUndercounted == true)
    {
        findings.append(QStringLiteral("undercount absorption and escape"));
    }
    else if (isAbsorptionUndercounted == true)
    {
        findings.append(QStringLiteral("undercount absorption"));
    }
    else if (isEscapeUndercounted == true)
    {
        findings.append(QStringLiteral("undercount escape"));
    }
    return findings.join(QStringLiteral(" and "));
}

class WorldPowerBudgetView final : public QWidget
{
public:
    WorldPowerBudgetView(RenderPreview* previewOrNull, WorldWorkspace* workspaceOrNull, QWidget* parentOrNull)
        : QWidget(parentOrNull), mPreview(previewOrNull), mWorkspace(workspaceOrNull),
          mMeasure(new QPushButton(QStringLiteral("Measure World power"), this)),
          mCancel(new QPushButton(QStringLiteral("Cancel"), this)), mDepth(new QSpinBox(this)),
          mDensity(new QSpinBox(this)), mStatus(new QLabel(this)),
          mOpenMaterial(new QPushButton(QStringLiteral("Open Material"), this)), mResults(new QWidget(this))
    {
        setObjectName(QStringLiteral("worldPowerBudgetTab"));
        QWidget* column = new QWidget(this);
        column->setMaximumWidth(WORLD_POWER_CONTENT_MAXIMUM_WIDTH);
        QHBoxLayout* page = new QHBoxLayout(this);
        page->addWidget(column, 1);
        page->addStretch();
        QVBoxLayout* layout = new QVBoxLayout(column);
        layout->setContentsMargins(0, 0, 0, 0);
        QLabel* description = new QLabel(
            QStringLiteral(
                "See how much light the loaded World emits, absorbs and loses to its surroundings. "
                "The CPU and GPU reference tracers measure the same World and report their results side by side."),
            column);
        description->setWordWrap(true);
        layout->addWidget(description);
        QLabel* requirements =
            new QLabel(QStringLiteral("Use a small World with opaque Diffuse materials, constant base colours, "
                                      "emissive meshes and a black environment. Turn off other lights, "
                                      "the atmosphere and any absorbing medium."),
                       column);
        requirements->setWordWrap(true);
        requirements->setProperty("visualRole", QStringLiteral("secondary"));
        layout->addWidget(requirements);
        QHBoxLayout* controls = new QHBoxLayout;
        mDepth->setRange(1, static_cast<int32>(MAXIMUM_REFERENCE_DEPTH));
        mDepth->setValue(static_cast<int32>(DEFAULT_REFERENCE_DEPTH));
        mDepth->setToolTip(QStringLiteral("Maximum number of scattering events per path. More bounces can account "
                                          "for light that stays in the World longer."));
        QLabel* depthLabel = new QLabel(QStringLiteral("Bounce depth"), column);
        depthLabel->setBuddy(mDepth);
        controls->addWidget(depthLabel);
        controls->addWidget(mDepth);
        mDensity->setRange(1, static_cast<int32>(MAX_WORLD_POWER_PROBE_DENSITY));
        mDensity->setSuffix(QStringLiteral("×"));
        mDensity->setObjectName(QStringLiteral("worldPowerProbeDensity"));
        mDensity->setToolTip(QStringLiteral("More probes improve the estimates of absorbed and escaped light and "
                                            "take longer to trace."));
        QLabel* densityLabel = new QLabel(QStringLiteral("Probe density"), column);
        densityLabel->setBuddy(mDensity);
        controls->addWidget(densityLabel);
        controls->addWidget(mDensity);
        mMeasure->setObjectName(QStringLiteral("measureWorldPower"));
        mMeasure->setProperty("visualRole", QStringLiteral("primary"));
        controls->addWidget(mMeasure);
        controls->addWidget(mCancel);
        controls->addStretch();
        layout->addLayout(controls);
        mStatus->setObjectName(QStringLiteral("worldPowerStatus"));
        mStatus->setTextFormat(Qt::PlainText);
        mStatus->setWordWrap(true);
        mStatus->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        layout->addWidget(mStatus);
        mOpenMaterial->setObjectName(QStringLiteral("openWorldPowerMaterial"));
        mOpenMaterial->hide();
        layout->addWidget(mOpenMaterial, 0, Qt::AlignLeft);
        mResults->setObjectName(QStringLiteral("worldPowerResults"));
        mResults->hide();
        QVBoxLayout* resultsLayout = new QVBoxLayout(mResults);
        resultsLayout->setContentsMargins(0, 0, 0, 0);
        QGridLayout* table = new QGridLayout;
        table->setHorizontalSpacing(design::SPACING_LARGE);
        mCpu = CreatePowerReadout(*table, mResults, 1);
        mGpu = CreatePowerReadout(*table, mResults, 2);
        table->addWidget(new QLabel(QStringLiteral("CPU oracle"), mResults), 0, 1);
        table->addWidget(new QLabel(QStringLiteral("GPU compute"), mResults), 0, 2);
        table->addWidget(new QLabel(QStringLiteral("Emitted"), mResults), 1, 0);
        table->addWidget(new QLabel(QStringLiteral("Absorbed"), mResults), 2, 0);
        constexpr int32 ESCAPED_ROW = 3;
        constexpr int32 RESIDUAL_ROW = 4;
        table->addWidget(new QLabel(QStringLiteral("Escaped"), mResults), ESCAPED_ROW, 0);
        table->addWidget(new QLabel(QStringLiteral("Signed residual"), mResults), RESIDUAL_ROW, 0);
        table->setColumnStretch(1, 1);
        table->setColumnStretch(2, 1);
        mCpu.Status->setObjectName(QStringLiteral("cpuWorldPowerStatus"));
        mGpu.Status->setObjectName(QStringLiteral("gpuWorldPowerStatus"));
        mCpu.Absorbed->setObjectName(QStringLiteral("cpuWorldPowerAbsorbed"));
        mGpu.Absorbed->setObjectName(QStringLiteral("gpuWorldPowerAbsorbed"));
        mCpu.Escaped->setObjectName(QStringLiteral("cpuWorldPowerEscaped"));
        mGpu.Escaped->setObjectName(QStringLiteral("gpuWorldPowerEscaped"));
        resultsLayout->addLayout(table);
        QLabel* units =
            new QLabel(QStringLiteral("Scene-linear flux (Rec. 709 weighted). Residual = emitted − absorbed − escaped. "
                                      "Sampling noise and the bounce limit contribute to the residual."),
                       mResults);
        units->setWordWrap(true);
        resultsLayout->addWidget(units);
        layout->addWidget(mResults);
        layout->addStretch();
        if (previewOrNull != nullptr)
        {
            connect(previewOrNull, &RenderPreview::Changed, this, &WorldPowerBudgetView::updateWorld);
            connect(previewOrNull, &RenderPreview::DeviceStopping, this, &WorldPowerBudgetView::stopForDevice);
            connect(previewOrNull, &RenderPreview::Stopped, this, &WorldPowerBudgetView::updateWorld);
            connect(previewOrNull, &QObject::destroyed, this, &WorldPowerBudgetView::updateWorld);
        }
        connect(mMeasure, &QPushButton::clicked, this, &WorldPowerBudgetView::startMeasurement);
        connect(mOpenMaterial, &QPushButton::clicked, this, &WorldPowerBudgetView::openMaterial);
        connect(mCancel, &QPushButton::clicked, this, [this]() {
            stopMeasurement();
            mStatus->setText(QStringLiteral("Measurement cancelled."));
        });
        connect(&mService, &QTimer::timeout, this, &WorldPowerBudgetView::serviceMeasurement);
        mService.setInterval(SERVICE_INTERVAL_MILLISECONDS);
        updateWorld();
    }

    ~WorldPowerBudgetView() override
    {
        stopMeasurement();
    }

private:
    void updateControls()
    {
        mMeasure->setEnabled(mPreview.isNull() == false && mPreview->HasDevice() == true &&
                             mPreview->Scene().Identity.isEmpty() == false && mIsMeasuring == false);
        mDepth->setEnabled(mIsMeasuring == false);
        mDensity->setEnabled(mIsMeasuring == false);
        mCancel->setVisible(mIsMeasuring == true);
        mOpenMaterial->setVisible(mMeasure->isEnabled() == true && mWorkspace.isNull() == false &&
                                  mProblemObjectId.isEmpty() == false);
    }

    void clearReadout(PowerReadout& inoutReadout)
    {
        inoutReadout.Status->clear();
        inoutReadout.Emitted->clear();
        inoutReadout.Absorbed->clear();
        inoutReadout.Escaped->clear();
        inoutReadout.Residual->clear();
        inoutReadout.Flux.reset();
    }

    void updateWorld()
    {
        const bool isMeasurePreviouslyEnabled = mMeasure->isEnabled();
        const QByteArray identity = mPreview.isNull() == false ? mPreview->Scene().Identity : QByteArray{};
        if (mWorldIdentity != identity)
        {
            stopMeasurement();
            mWorldIdentity = identity;
            clearReadout(mCpu);
            clearReadout(mGpu);
            mResults->hide();
            mStatus->clear();
            mProblemObjectId.clear();
            mMaterialProblem.clear();
        }
        updateControls();
        if (mPreview.isNull() == true || mPreview->HasDevice() == false)
        {
            mStatus->setText(QStringLiteral("Open a World in the viewport and wait for its first frame."));
        }
        else if (identity.isEmpty() == true)
        {
            mStatus->setText(QStringLiteral("Load a World to measure its light."));
        }
        else if (isMeasurePreviouslyEnabled == false && mMeasure->isEnabled() == true)
        {
            mStatus->clear();
        }
    }

    void startMeasurement()
    {
        if (mMeasure->isEnabled() == false || mPreview.isNull() == true)
        {
            return;
        }
        clearReadout(mCpu);
        clearReadout(mGpu);
        mResults->hide();
        const RenderScene& scene = mPreview->Scene();
        const QString error =
            BuildWorldPowerProbes(scene, static_cast<uint32>(mDensity->value()), mProbes, &mProblemObjectId);
        mMaterialProblem = error;
        if (error.isEmpty() == false)
        {
            mStatus->setText(error);
            updateControls();
            return;
        }
        mIsMeasuring = true;
        mResults->show();
        mPreview->BeginGpuCapture();
        mTraversal = renderer::ReferenceTraversal::CpuOracle;
        mStatus->setText(QStringLiteral("Tracing matched whole-World radiance probes."));
        startBackend();
        mService.start();
        updateControls();
    }

    void openMaterial()
    {
        if (mWorkspace.isNull() == true || mProblemObjectId.isEmpty() == true)
        {
            return;
        }
        const QString navigationError = mWorkspace->RevealPowerMaterial(mProblemObjectId);
        if (mMaterialProblem.isEmpty() == false)
        {
            mStatus->setText(navigationError.isEmpty() == true
                                 ? mMaterialProblem
                                 : mMaterialProblem + QLatin1Char('\n') + navigationError);
        }
    }

    PowerReadout& getReadout() noexcept
    {
        return mTraversal == renderer::ReferenceTraversal::CpuOracle ? mCpu : mGpu;
    }

    void startBackend()
    {
        const uint32 height = static_cast<uint32>(mProbes.Rays.GetSize() / mProbes.RowWidth);
        ViewportReferenceSettings settings;
        settings.LongSide = mProbes.RowWidth;
        settings.Samples = SAMPLES_PER_PROBE;
        settings.MaxDepth = static_cast<uint32>(mDepth->value());
        settings.Traversal = mTraversal;
        settings.ProbeRays = {mProbes.Rays.GetData(), mProbes.Rays.GetSize()};
        renderer::ViewDescription view;
        view.OrthographicCamera = true;
        const QSize extent(static_cast<int32>(mProbes.RowWidth), static_cast<int32>(height));
        QString error;
        if (mCapture.Start(mPreview->GetDevice(),
                           mPreview->GetSurface(),
                           mPreview->Scene(),
                           view,
                           extent,
                           settings,
                           error) == false)
        {
            getReadout().Status->setText(error);
            return;
        }
        getReadout().Status->setText(QStringLiteral("Preparing…"));
    }

    void publishBackend()
    {
        PowerReadout& readout = getReadout();
        Array<renderer::ReferencePixel> pixels;
        QString error;
        if (mCapture.CopyPixels(pixels, error) == false)
        {
            readout.Status->setText(error);
            return;
        }
        WorldPowerFlux flux;
        if (IntegrateWorldPower(mProbes, {pixels.GetData(), pixels.GetSize()}, flux) == false)
        {
            readout.Status->setText(
                QStringLiteral("Probe capture returned incomplete or invalid radiance. Measure again."));
            return;
        }
        readout.Flux = flux;
        const float64 total = math::Dot(flux.Emitted, WORLD_POWER_REC709_WEIGHTS);
        readout.Emitted->setText(FormatPower(flux.Emitted, total));
        readout.Absorbed->setText(FormatPower(flux.Absorbed, total));
        readout.Escaped->setText(FormatPower(flux.Escaped, total));
        readout.Residual->setText(FormatPower(flux.Emitted - flux.Absorbed - flux.Escaped, total));
        readout.Status->setText(
            QStringLiteral("Complete at depth %1, density %2×").arg(mDepth->value()).arg(mDensity->value()));
    }

    void serviceMeasurement()
    {
        if (mPreview.isNull() == true || mPreview->HasOpenViewportSubmission() == true)
        {
            return;
        }
        const ViewportReferencePhase phase = mCapture.Service(REFERENCE_SERVICE_BUDGET_NANOSECONDS);
        if (phase == ViewportReferencePhase::Preparing)
        {
            return;
        }
        if (phase == ViewportReferencePhase::Tracing)
        {
            renderer::ReferenceCaptureInfo info;
            if (mCapture.GetInfo(info) == true)
            {
                getReadout().Status->setText(QStringLiteral("Tracing (%1/%2 samples per probe)…")
                                                 .arg(info.MinimumSamples)
                                                 .arg(info.TargetSamples));
            }
            return;
        }
        if (phase == ViewportReferencePhase::Complete)
        {
            publishBackend();
        }
        else if (phase == ViewportReferencePhase::Failed)
        {
            getReadout().Status->setText(mCapture.GetError());
        }
        mCapture.Release();
        if (mTraversal == renderer::ReferenceTraversal::CpuOracle)
        {
            mTraversal = renderer::ReferenceTraversal::GpuCompute;
            startBackend();
            return;
        }
        if (HasLargeResidual(mCpu.Flux) == true || HasLargeResidual(mGpu.Flux) == true)
        {
            startEmitterCheck();
            return;
        }
        stopMeasurement();
        mStatus->setText(mCpu.Flux.has_value() == true && mGpu.Flux.has_value() == true
                             ? QStringLiteral("Both measurements finished with a residual within %1 of emitted power.")
                                   .arg(FormatFraction(WORLD_POWER_LARGE_RESIDUAL_FRACTION))
                             : QStringLiteral("Measurement incomplete. Check each backend’s status."));
    }

    void startEmitterCheck()
    {
        mService.stop();
        WorldPowerGeometry geometry = foundation::Move(mProbes.Geometry);
        mProbes = {};
        mStatus->setText(QStringLiteral("Large residual. Checking rays launched directly from the emitters…"));
        QFutureWatcher<WorldPowerEmitterReport>* watcher = new QFutureWatcher<WorldPowerEmitterReport>(this);
        mEmitterCheckOrNull = watcher;
        connect(watcher, &QFutureWatcher<WorldPowerEmitterReport>::finished, this, [this, watcher]() {
            if (mEmitterCheckOrNull == watcher)
            {
                publishEmitterCheck(watcher->result());
                stopMeasurement();
            }
        });
        watcher->setFuture(
            QtConcurrent::run([geometry = foundation::Move(geometry)]() { return CheckWorldPowerEmitters(geometry); }));
        mPreview->EndGpuCapture();
    }

    void publishEmitterCheck(const WorldPowerEmitterReport& report)
    {
        const QString cpuFinding = DescribePowerDiscrepancy(mCpu.Flux, report);
        const QString gpuFinding = DescribePowerDiscrepancy(mGpu.Flux, report);
        const bool hasDiscrepancy = cpuFinding.isEmpty() == false || gpuFinding.isEmpty() == false;
        QStringList result;
        if (hasDiscrepancy == true)
        {
            result.append(QStringLiteral("Measurement discrepancy."));
            if (cpuFinding == gpuFinding)
            {
                result.append(QStringLiteral("The CPU and GPU probes %1.").arg(cpuFinding));
            }
            else if (cpuFinding.isEmpty() == true)
            {
                result.append(QStringLiteral("The GPU probes %1.").arg(gpuFinding));
            }
            else if (gpuFinding.isEmpty() == true)
            {
                result.append(QStringLiteral("The CPU probes %1.").arg(cpuFinding));
            }
            else
            {
                result.append(QStringLiteral("The CPU probes %1. The GPU probes %2.").arg(cpuFinding, gpuFinding));
            }
        }
        if (report.IsAvailable == false)
        {
            result.append(QStringLiteral("The emitter check could not trace the scene geometry. Check mesh transforms "
                                         "and World scale, then measure again."));
        }
        else
        {
            if (hasDiscrepancy == false)
            {
                result.append(QStringLiteral("Large residual. The emitter check found no direct-light discrepancy. "
                                             "The cause remains inconclusive."));
            }
            if (report.StrongestAbsorber.isEmpty() == false)
            {
                result.append(QStringLiteral("“%1” absorbs about %2 of emitted power on first contact.")
                                  .arg(report.StrongestAbsorber, FormatFraction(report.StrongestAbsorbedFraction)));
            }
            const float64 remaining = math::Max(0.0, 1 - report.DirectAbsorbedFraction - report.DirectEscapedFraction);
            result.append(QStringLiteral("Emitter check found %1 absorbed on first contact, %2 escaping directly "
                                         "and %3 continuing after reflection.")
                              .arg(FormatFraction(report.DirectAbsorbedFraction),
                                   FormatFraction(report.DirectEscapedFraction),
                                   FormatFraction(remaining)));
            result.append(hasDiscrepancy == true
                              ? QStringLiteral("Increase Probe density and measure again to see whether the "
                                               "whole-World estimates improve.")
                              : QStringLiteral("Increase Bounce depth to check for late bounces, or Probe density "
                                               "to check for sampling error."));
        }
        mStatus->setText(result.join(QLatin1Char('\n')));
    }

    void stopMeasurement()
    {
        if (mIsMeasuring == false)
        {
            return;
        }
        mService.stop();
        mCapture.Release();
        mProbes = {};
        mIsMeasuring = false;
        if (mEmitterCheckOrNull != nullptr)
        {
            mEmitterCheckOrNull->disconnect(this);
            mEmitterCheckOrNull->deleteLater();
            mEmitterCheckOrNull = nullptr;
        }
        else if (mPreview.isNull() == false)
        {
            mPreview->EndGpuCapture();
        }
        updateControls();
    }

    void stopForDevice()
    {
        if (mIsMeasuring == true)
        {
            stopMeasurement();
            mStatus->setText(QStringLiteral("The viewport device stopped. Reopen the World and measure again."));
        }
    }

    QPointer<RenderPreview> mPreview;
    QPointer<WorldWorkspace> mWorkspace;
    QPushButton* mMeasure;
    QPushButton* mCancel;
    QSpinBox* mDepth;
    QSpinBox* mDensity;
    QLabel* mStatus;
    QPushButton* mOpenMaterial;
    QWidget* mResults;
    PowerReadout mCpu{};
    PowerReadout mGpu{};
    QFutureWatcher<WorldPowerEmitterReport>* mEmitterCheckOrNull = nullptr;
    QTimer mService;
    ViewportReferenceCapture mCapture;
    WorldPowerProbes mProbes;
    QByteArray mWorldIdentity;
    QString mProblemObjectId;
    QString mMaterialProblem;
    renderer::ReferenceTraversal mTraversal = renderer::ReferenceTraversal::CpuOracle;
    bool mIsMeasuring = false;
};
} // namespace

QWidget*
CreateWorldPowerBudgetView(RenderPreview* previewOrNull, WorldWorkspace* workspaceOrNull, QWidget* parentOrNull)
{
    return new WorldPowerBudgetView(previewOrNull, workspaceOrNull, parentOrNull);
}
} // namespace ludus::editor
