#include "internal/world_sequence_timeline.h"

#include "internal/render_graph_capture_profile.h"
#include "internal/render_graph_preview.h"
#include "internal/render_scene.h"
#include "internal/renderer_workspace.h"
#include "internal/viewport_graph_capture.h"
#include "internal/world_document.h"

#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/runtime/sequence_capture/raster.hpp>

#include <QCheckBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QIcon>
#include <QLabel>
#include <QListWidget>
#include <QPixmap>
#include <QProgressBar>
#include <QPushButton>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTimer>
#include <limits>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace capture = runtime::sequence_capture;
namespace rr = graphics::renderer;
namespace rhi = graphics::rhi;
namespace sequence = content::sequence_content;
namespace sequencer = gameplay::sequencer;
using Status = capture::SequenceCaptureStatus;
constexpr int DEFAULT_WIDTH = 640;
constexpr int DEFAULT_HEIGHT = 360;
constexpr int DEFAULT_SAMPLES = 32;
constexpr int MAX_RATE = 240;
constexpr int SERVICE_INTERVAL_MS = 8;
constexpr float32 STILL_THRESHOLD = 0.001F;
constexpr int PROOF_WIDTH = 320;
constexpr int PROOF_HEIGHT = 180;

std::string_view GetBytes(const QByteArray& bytes)
{
    return {bytes.constData(), static_cast<usize>(bytes.size())};
}

QString GetProblem(Status status)
{
    const std::string_view name = capture::GetSequenceCaptureStatusName(status);
    return QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size()));
}

QByteArray GetBackendName(rhi::Backend backend)
{
    switch (backend)
    {
        case rhi::Backend::Vulkan:
            return "Vulkan";
        case rhi::Backend::Metal:
            return "Metal";
        case rhi::Backend::Direct3D12:
            return "Direct3D12";
        case rhi::Backend::WebGPU:
            return "WebGPU";
        case rhi::Backend::WebGL2:
            return "WebGL2";
    }
    return {};
}

struct Framing final
{
    math::Vector3 Direction{};
    float32 CenterX = 0;
    float32 Width = 0;
    float32 Height = 0;
    bool HasBounds = false;
};

Framing MeasureSubject(const RenderScene& scene, const QString& subject, const rr::ViewDescription& view)
{
    math::Aabb3 box;
    if (subject.isEmpty() == true || scene.TryGetBounds(subject, box) == false)
    {
        return {};
    }
    math::Aabb3 projected = math::EmptyAabb3();
    for (const float32 x : {box.Min.X, box.Max.X})
    {
        for (const float32 y : {box.Min.Y, box.Max.Y})
        {
            for (const float32 z : {box.Min.Z, box.Max.Z})
            {
                const math::Vector4 point = view.WorldToClip * math::Vector4{x, y, z, 1};
                if (point.W <= 0)
                {
                    return {};
                }
                const float32 u = point.X / point.W;
                const float32 v = point.Y / point.W;
                projected.Min.X = math::Min(projected.Min.X, u);
                projected.Min.Y = math::Min(projected.Min.Y, v);
                projected.Max.X = math::Max(projected.Max.X, u);
                projected.Max.Y = math::Max(projected.Max.Y, v);
            }
        }
    }
    return
    {
        .Direction = view.CameraPosition - (box.Min + box.Max) * 0.5F,
        .CenterX = (projected.Max.X + projected.Min.X) * 0.5F * 0.5F,
        .Width = (projected.Max.X - projected.Min.X) * 0.5F,
        .Height = (projected.Max.Y - projected.Min.Y) * 0.5F,
        .HasBounds = true,
    };
}

// Own all borrowed extraction data until the private graph releases its scene. A fresh Load
// for each absolute ordinal resets both temporal history and acceleration structures.
class SequenceGraphRenderer final : public capture::SequenceFrameRenderer
{
public:
    SequenceGraphRenderer(RenderPreview& inoutPreview, const SequenceSceneAdapter& adapter)
        : mPreview(inoutPreview), mAdapter(adapter), mFrozen(inoutPreview.Scene()),
          mDeviceSerial(inoutPreview.GetDeviceSerial())
    {
    }

    bool Freeze(RendererWorkspace& inoutWorkspace)
    {
        const RenderGraphPreview* graphOrNull = inoutWorkspace.GetPreviewOrNull();
        if (graphOrNull == nullptr || mPreview.IsProjectGraphShown() == false)
        {
            Error = QObject::tr("Show the built project graph in the World viewport first.");
            return false;
        }
        Error = FindViewportGraphCaptureProblem(*graphOrNull);
        if (Error.isEmpty() == false)
        {
            return false;
        }
        mSource = GetViewportRasterSource(*graphOrNull);
        if (ViewportGraphCapture::ReadGenerationIdentity(mSource, mGeneration, Error) == false)
        {
            return false;
        }
        const RenderGraphPreviewSource& active = graphOrNull->GetActiveSource();
        if (active.Generation.isEmpty() == false && active.Generation != mGeneration.toHex())
        {
            Error = QObject::tr("Wait for the selected graph generation to become visible and retry.");
            return false;
        }
        RenderGraphCaptureProfile* profileOrNull = inoutWorkspace.GetCaptureProfileOrNull();
        if (profileOrNull != nullptr)
        {
            profileOrNull->Request(mGeneration);
            if (profileOrNull->IsReadyFor(mGeneration) == false)
            {
                Error =
                    QObject::tr("Wait for the capture profile to build and retry. %1").arg(profileOrNull->GetError());
                return false;
            }
            mProfile = profileOrNull->GetPackagePath();
        }
        if (ViewportGraphCapture::ReadPackage(mProfile.isEmpty() == true ? mSource.PackagePath : mProfile, mPackage) ==
            false)
        {
            Error = QObject::tr("Build the selected graph, then retry the sequence.");
            return false;
        }
        return true;
    }

    bool Load(uint32 samples)
    {
        QSize extent;
        if (mPreview.GetDeviceSerial() != mDeviceSerial)
        {
            Error = QObject::tr("The device changed. Reopen the capture dialog.");
            return false;
        }
        if (mGraph.Load(mPreview.GetDevice(),
                        mPreview.GetSurface(),
                        mSource,
                        mProfile,
                        Size,
                        samples,
                        extent,
                        Error,
                        mFrozen.Identity,
                        mPackage,
                        mGeneration) == false)
        {
            return false;
        }
        if (extent != Size)
        {
            Error = QObject::tr("Choose an unscaled output matching the requested capture dimensions.");
            mGraph.Release();
            return false;
        }
        return true;
    }

    Status Begin(const capture::SequenceCaptureFrame& frame,
                 BorrowedView<const sequencer::SequenceTargetOverride> overrides,
                 uint32 width,
                 uint32 height) noexcept override
    {
        if (Load(frame.Samples) == false)
        {
            return Status::RenderFailed;
        }
        SequencePreviewSample poses;
        SequenceSceneAdapter::PreviewLimits limits;
        mAdapter.MakePreview(overrides, poses, limits);
        if (limits.Collapsed.isEmpty() == false || limits.HiddenInWorld.isEmpty() == false ||
            limits.MovedFoliage.isEmpty() == false)
        {
            Error = QObject::tr("Restore the missing geometry or remove the unsupported movement on %1 %2 %3.")
                        .arg(limits.Collapsed, limits.HiddenInWorld, limits.MovedFoliage);
            return Status::UnsupportedAnimation;
        }
        mPosed = mFrozen;
        poses.ApplyToScene(mPosed);
        rr::ViewDescription view;
        if (capture::TryBuildSequenceView(frame.Camera, width, height, view) != rhi::RasterStatus::Ready)
        {
            Error = QObject::tr("Move the active camera within the admitted World range and check its projection.");
            return Status::OutOfRange;
        }
        mFrame = frame;
        if (IsProof == true)
        {
            mSubject = MeasureSubject(mPosed, Subject, view);
            if (Subject.isEmpty() == false &&
                (mSubject.HasBounds == false || poses.HiddenObjects.contains(Subject) == true))
            {
                Error = QObject::tr("Select a visible bound mesh in front of both cameras or clear the subject.");
                return Status::InvalidSequence;
            }
        }
        return mGraph.Begin(mPosed, view, Error, frame.SamplingRevision) == true ? Status::Success
                                                                                 : Status::RenderFailed;
    }

    Status Poll(capture::SequenceFrameImage& outImage) noexcept override
    {
        if (mPreview.GetDeviceSerial() != mDeviceSerial)
        {
            Error = QObject::tr("Restore the viewport device and start a fresh run.");
            return Status::RenderFailed;
        }
        const rr::RenderGraphCapturePhase phase = mGraph.Service();
        if (phase == rr::RenderGraphCapturePhase::Failed || phase == rr::RenderGraphCapturePhase::Stopped ||
            phase == rr::RenderGraphCapturePhase::Idle)
        {
            Error = mGraph.GetError();
            return Status::RenderFailed;
        }
        if (phase != rr::RenderGraphCapturePhase::Complete)
        {
            return Status::Pending;
        }
        const rr::RenderGraphCaptureInfo info = mGraph.GetInfo();
        mDisplay = mGraph.MakeDisplayImage(mGraph.GetDisplayTransform()).convertToFormat(QImage::Format_RGBA8888);
        if (mDisplay.isNull() == true || mGraph.EncodeLinear(mLinear) == false)
        {
            return Status::ReadbackFailed;
        }
        outImage =
        {
            .Pixels = {mDisplay.constBits(), static_cast<usize>(mDisplay.sizeInBytes())},
            .RowPitch = static_cast<usize>(mDisplay.bytesPerLine()),
            .Width = info.Width,
            .Height = info.Height,
            .Linear = {mLinear.GetData(), mLinear.GetSize()},
            .Warmup = info.WarmupSamples,
        };
        return Status::Success;
    }

    void Abandon() noexcept override
    {
        mGraph.Release();
    }

    void ResetProof()
    {
        Error.clear();
        mPrevious = {};
    }

    void AddProof(QListWidget& inoutList)
    {
        QString text = QObject::tr("Frame %1 · tick %2 + %3/%4 · camera %5")
                           .arg(mFrame.Ordinal)
                           .arg(mFrame.Time.Tick)
                           .arg(mFrame.Time.Numerator)
                           .arg(mFrame.Time.Denominator)
                           .arg(mFrame.CameraBindingId);
        if (mSubject.HasBounds == true)
        {
            text += QObject::tr("\n%1 · width %2 · height %3 (frame fractions)")
                        .arg(Subject)
                        .arg(static_cast<float64>(mSubject.Width))
                        .arg(static_cast<float64>(mSubject.Height));
            if (mPrevious.HasBounds == true)
            {
                const float32 angle = math::Atan2(math::Length(math::Cross(mPrevious.Direction, mSubject.Direction)),
                                                  math::Dot(mPrevious.Direction, mSubject.Direction));
                const float32 dx = mSubject.CenterX - mPrevious.CenterX;
                if (mPriorInterval != mFrame.CameraIntervalIndex)
                {
                    text += QObject::tr("\nView change %1 rad").arg(static_cast<float64>(angle));
                }
                else if (mPreviousOrdinal + 1 == mFrame.Ordinal)
                {
                    text += math::Abs(dx) <= STILL_THRESHOLD ? QObject::tr("\nStill")
                            : dx > 0                         ? QObject::tr("\nMoving right")
                                                             : QObject::tr("\nMoving left");
                }
            }
        }
        mPrevious = mSubject;
        mPreviousOrdinal = mFrame.Ordinal;
        mPriorInterval = mFrame.CameraIntervalIndex;
        inoutList.addItem(new QListWidgetItem(
            QIcon(QPixmap::fromImage(mDisplay.scaled(PROOF_WIDTH, PROOF_HEIGHT, Qt::KeepAspectRatio))),
            text));
    }

    QSize Size;
    QString Error;
    QString Subject;
    bool IsProof = false;

private:
    RenderPreview& mPreview;
    SequenceSceneAdapter mAdapter;
    RenderScene mFrozen;
    RenderScene mPosed;
    uint64 mDeviceSerial = 0;
    ViewportRasterSource mSource;
    QString mProfile;
    QByteArray mPackage;
    QByteArray mGeneration;
    capture::SequenceCaptureFrame mFrame;
    QImage mDisplay;
    Array<uint8> mLinear;
    Framing mSubject;
    Framing mPrevious;
    uint64 mPreviousOrdinal = 0;
    usize mPriorInterval = 0;
    ViewportGraphCapture mGraph;
};

QList<uint64> PickProof(const capture::SequenceCapturePlan& plan)
{
    const uint64 count = plan.GetFrameCount();
    QList<uint64> proof;
    usize interval = 0;
    uint64 cut = 0;
    for (uint64 ordinal = 0; ordinal < count; ++ordinal)
    {
        capture::SequenceCaptureFrame frame;
        if (capture::TryGetSequenceCaptureFrame(plan, ordinal, frame) != Status::Success)
        {
            return {};
        }
        if (ordinal != 0 && interval != frame.CameraIntervalIndex)
        {
            cut = ordinal;
            break;
        }
        interval = frame.CameraIntervalIndex;
    }
    for (uint64 ordinal = 0; ordinal < count; ++ordinal)
    {
        if (ordinal == 0 || ordinal == count / 2 || ordinal + 1 == count ||
            (cut != 0 && ordinal + 2 >= cut && ordinal <= cut + 1))
        {
            proof.append(ordinal);
        }
    }
    return proof;
}
} // namespace

void WorldSequenceTimeline::SetCaptureWorkspace(RendererWorkspace& inoutWorkspace)
{
    mCaptureWorkspaceOrNull = &inoutWorkspace;
}

void WorldSequenceTimeline::exportSequence()
{
    if (mPreviewOrNull.isNull() == true || mCaptureWorkspaceOrNull.isNull() == true || mWorldOrNull == nullptr ||
        mIsPreviewing == false || mHasPreparationProblem == true || mWorldOrNull->Dirty() == true ||
        mSequencePath.isEmpty() == true || mSession.GetHistory().isClean() == false ||
        mStagedPlacement.isEmpty() == false)
    {
        showProblem(tr("Save the World and sequence, resolve bindings and start Preview before rendering."));
        return;
    }
    setPlaying(false);
    captureWorld();
    const QByteArray source = mSession.GetSource();
    const QByteArray sequenceName = QFileInfo(mSequencePath).fileName().toUtf8();
    const QByteArray digest = QCryptographicHash::hash(source, QCryptographicHash::Sha256).toHex();
    const QByteArray world = QFileInfo(mWorldPath).fileName().toUtf8();
    SequenceGraphRenderer renderer(*mPreviewOrNull, mAdapter);
    if (renderer.Freeze(*mCaptureWorkspaceOrNull) == false)
    {
        showProblem(renderer.Error);
        return;
    }
    const QByteArray sceneIdentity = mCapturedScene;
    const SequenceSceneAdapter adapter = mAdapter;
    const QString selected = mSelected;
    sequence::SequenceDocument frozen;
    sequence::SequenceContentError problem;
    sequence::SequenceDefinitionView definition;
    if (sequence::TryReadSequenceSource(GetBytes(source), frozen, problem) !=
            sequence::SequenceContentStatus::Success ||
        sequence::TryMakeSequenceDefinition(frozen, definition) != sequence::SequenceContentStatus::Success)
    {
        showProblem(tr("Free memory, then reopen the saved sequence."));
        return;
    }
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Render image sequence · Independent graph images"));
    QFormLayout layout(&dialog);
    QSpinBox width;
    QSpinBox height;
    QSpinBox rate;
    QSpinBox samples;
    QSpinBox proofSamples;
    QSpinBox seed;
    width.setRange(1, capture::MAX_SEQUENCE_CAPTURE_EXTENT);
    height.setRange(1, capture::MAX_SEQUENCE_CAPTURE_EXTENT);
    width.setValue(DEFAULT_WIDTH);
    height.setValue(DEFAULT_HEIGHT);
    rate.setRange(1, MAX_RATE);
    rate.setValue(capture::DEFAULT_SEQUENCE_CAPTURE_FRAMES_PER_SECOND);
    samples.setRange(2, rr::MAX_RENDER_GRAPH_CAPTURE_SAMPLES);
    samples.setValue(DEFAULT_SAMPLES);
    proofSamples.setRange(1, samples.value() - 1);
    seed.setRange(1, std::numeric_limits<int>::max());
    connect(&samples, &QSpinBox::valueChanged, &dialog, [&proofSamples](int value) {
        proofSamples.setMaximum(value - 1);
    });
    layout.addRow(tr("Width (px)"), &width);
    layout.addRow(tr("Height (px)"), &height);
    layout.addRow(tr("Frames / second"), &rate);
    layout.addRow(tr("Seed"), &seed);
    layout.addRow(tr("Proof samples / pixel"), &proofSamples);
    layout.addRow(tr("Full samples / pixel"), &samples);
    QCheckBox subject(tr("Inspect framing of %1").arg(mSelected));
    subject.setVisible(selected.isEmpty() == false);
    layout.addRow(&subject);
    QListWidget frames;
    frames.setIconSize({PROOF_WIDTH, PROOF_HEIGHT});
    layout.addRow(&frames);
    QLabel message(tr("Proof samples the start, middle, end and both sides of the first camera cut."));
    message.setWordWrap(true);
    message.setTextFormat(Qt::PlainText);
    message.setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout.addRow(&message);
    QDialogButtonBox buttons(QDialogButtonBox::Close);
    QPushButton* proof = buttons.addButton(tr("Render proof…"), QDialogButtonBox::ActionRole);
    QPushButton* full = buttons.addButton(tr("Render all…"), QDialogButtonBox::ActionRole);
    layout.addRow(&buttons);
    connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    capture::SequenceCapturePlan plan;
    const auto run = [&](bool isProof) {
        if (mPreviewOrNull.isNull() == true || mSession.GetSource() != source ||
            sceneIdentity != mPreviewOrNull->Scene().Identity || mWorldOrNull == nullptr ||
            mWorldOrNull->Dirty() == true)
        {
            message.setText(tr("The source changed. Close this dialog and start again."));
            return;
        }
        if (plan.IsPrepared() == false)
        {
            capture::SequenceCaptureDiagnostic diagnostic;
            const capture::SequenceCaptureSettings settings
            {
                .Rate = {static_cast<uint32>(rate.value()), 1},
                .Width = static_cast<uint32>(width.value()),
                .Height = static_cast<uint32>(height.value()),
                .Limits = sequence::GetSequenceContentLimits(),
            };
            const Status prepared = capture::TryPrepareSequenceCapture(definition.GetDefinition(),
                                                                       adapter.GetCatalog(),
                                                                       settings,
                                                                       plan,
                                                                       diagnostic);
            if (prepared != Status::Success)
            {
                message.setText(tr("%1 at frame %2. Check camera coverage, binding %3, range and extent.")
                                    .arg(GetProblem(prepared))
                                    .arg(diagnostic.Ordinal)
                                    .arg(diagnostic.Sequence.BindingId));
                return;
            }
        }
        renderer.Size = {width.value(), height.value()};
        if (subject.isChecked() == true && findBinding(selected) == 0)
        {
            message.setText(tr("Bind %1 to the sequence or clear the framing check.").arg(selected));
            plan = {};
            return;
        }
        renderer.Subject = subject.isChecked() == true ? selected : QString{};
        renderer.ResetProof();
        renderer.IsProof = isProof;
        const uint32 target = static_cast<uint32>(isProof == true ? proofSamples.value() : samples.value());
        if (renderer.Load(target) == false)
        {
            message.setText(renderer.Error);
            plan = {};
            return;
        }
        renderer.Abandon();
        const QList<uint64> chosen = isProof == true ? PickProof(plan) : QList<uint64>{};
        if (isProof == true && chosen.isEmpty() == true)
        {
            message.setText(tr("Repair the camera cut and try again."));
            return;
        }
        const QString root = QFileDialog::getExistingDirectory(&dialog, tr("Choose parent for a fresh run directory"));
        if (root.isEmpty() == true)
        {
            plan = {};
            return;
        }
        QTemporaryDir directory(
            QDir(root).filePath(isProof == true ? QStringLiteral("proof-XXXXXX") : QStringLiteral("sequence-XXXXXX")));
        if (directory.isValid() == false)
        {
            message.setText(tr("Choose another writable directory with sufficient free space."));
            plan = {};
            return;
        }
        directory.setAutoRemove(false);
        rhi::DeviceInfo device;
        if (rhi::GetDeviceInfo(mPreviewOrNull->GetDevice(), device) != rhi::DeviceStatus::Ready)
        {
            message.setText(tr("Restore the viewport device, then reopen this dialog."));
            return;
        }
        const QByteArray backend = GetBackendName(device.Startup.SelectedBackend);
        const capture::SequenceCaptureRunDescription description
        {
            .Sequence = GetBytes(sequenceName),
            .SequenceDigest = GetBytes(digest),
            .World = GetBytes(world),
            .Backend = GetBytes(backend),
            .Adapter = {device.Adapter.Name.GetData(), device.Adapter.Name.GetSize()},
            .RendererProfile = "graph-accumulate",
            .Samples = target,
            .Seed = static_cast<uint64>(seed.value()),
            .Proof = {chosen.constData(), static_cast<usize>(chosen.size())},
        };
        capture::SequenceCaptureRunner runner;
        Status result = runner.Start(plan, description, GetBytes(directory.path().toUtf8()));
        if (result != Status::Success)
        {
            message.setText(
                tr("%1. Check the output path and reduce the extent or frame range.").arg(GetProblem(result)));
            plan = {};
            return;
        }
        for (QSpinBox* setting : {&width, &height, &rate, &seed, &proofSamples, &samples})
        {
            setting->setEnabled(false);
        }
        subject.setEnabled(false);
        if (isProof == true)
        {
            frames.clear();
        }
        QDialog progress(&dialog);
        progress.setWindowTitle(tr("Rendering sequence"));
        QFormLayout progressLayout(&progress);
        QLabel current(tr("Preparing graph"));
        QProgressBar completed;
        completed.setRange(
            0,
            static_cast<int>(isProof == true ? static_cast<uint64>(chosen.size()) : plan.GetFrameCount()));
        completed.setValue(0);
        QDialogButtonBox cancel(QDialogButtonBox::Cancel);
        progressLayout.addRow(&current);
        progressLayout.addRow(&completed);
        progressLayout.addRow(&cancel);
        connect(&cancel, &QDialogButtonBox::rejected, &progress, &QDialog::reject);
        QTimer timer;
        connect(&timer, &QTimer::timeout, &progress, [&]() {
            const usize before = runner.GetCommittedFrameCount();
            result = runner.Service(renderer);
            if (result != Status::Pending)
            {
                timer.stop();
                progress.accept();
                return;
            }
            if (before != runner.GetCommittedFrameCount())
            {
                if (isProof == true)
                {
                    renderer.AddProof(frames);
                }
                completed.setValue(static_cast<int>(runner.GetCommittedFrameCount()));
            }
            current.setText(tr("Frame %1 · %2 samples per pixel").arg(runner.GetNextOrdinal()).arg(target));
        });
        mPreviewOrNull->BeginGpuCapture();
        timer.start(SERVICE_INTERVAL_MS);
        progress.exec();
        timer.stop();
        if (runner.GetState() == capture::SequenceCaptureRunState::Running)
        {
            result = runner.Cancel(renderer);
        }
        renderer.Abandon();
        mPreviewOrNull->EndGpuCapture();
        message.setText(tr("%1 · %2 committed · %3\n%4")
                            .arg(GetProblem(result))
                            .arg(runner.GetCommittedFrameCount())
                            .arg(directory.path(), renderer.Error));
        if (runner.GetState() == capture::SequenceCaptureRunState::Failed)
        {
            message.setText(message.text() + tr("\nFailed at frame %1.").arg(runner.GetNextOrdinal()));
        }
    };
    connect(proof, &QPushButton::clicked, &dialog, [&run]() { run(true); });
    connect(full, &QPushButton::clicked, &dialog, [&run]() { run(false); });
    dialog.exec();
}
} // namespace ludus::editor
