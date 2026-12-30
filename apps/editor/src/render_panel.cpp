#include "internal/render_panel.h"
#include "internal/preview_shading.h"
#include "internal/preview_viewport.h"
#include "internal/render_load_job.h"
#include "internal/render_scene.h"
#include "internal/world_probe_volume.h"

#include <ludus/graphics/renderer/lighting.hpp>

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include "internal/play_viewport_source.h"
#    include "internal/viewport_debug_text.h"
#    include <ludus/foundation/logging/debug_text.hpp>

#    include <ludus/graphics/rhi/native_interop.h>
#endif

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QList>
#include <QMenu>
#include <QPair>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSlider>
#include <QToolButton>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
/// What the "Viewport" menu offers; the latest viewport status follows it in the button's tooltip.
const QString VIEWPORT_MENU_TOOLTIP =
    QStringLiteral("Resume, pause or reload the viewport, tint the selection, or show camera and diagnostics.");
} // namespace
RenderPanel::RenderPanel(QWidget* parent) : QWidget(parent), Preview_(this)
{
    setObjectName(QStringLiteral("worldRenderPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    Viewport_ = new PreviewViewport(&Preview_, this);
    Viewport_->setObjectName(QStringLiteral("worldViewport"));
    Viewport_->hide();
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    Preview_.SetPresentationVisible(false);
#endif
    Open_ = new QPushButton(QStringLiteral("Resume viewport"), this);
    Open_->setObjectName(QStringLiteral("worldPreview3D"));
    Open_->setToolTip(QStringLiteral("Validate the World snapshot and project render.preview.json, then resume the "
                                     "embedded viewport."));
    Refresh_ = new QPushButton(QStringLiteral("Reload preview assets"), this);
    Refresh_->setObjectName(QStringLiteral("worldPreviewReload"));
    Stop_ = new QPushButton(QStringLiteral("Pause viewport"), this);
    Stop_->setObjectName(QStringLiteral("worldPreviewStop"));
    auto* details = new QPushButton(QStringLiteral("Camera and diagnostics ▸"), this);
    details->setCheckable(true);
    details->setObjectName(QStringLiteral("worldPreviewDetails"));
    Tint_ = new QPushButton(QStringLiteral("Tint…"), this);
    Tint_->setObjectName(QStringLiteral("worldPickTint"));
    Tint_->setToolTip(QStringLiteral("Load valid preview bindings, select a renderable and finish pending fields. The "
                                     "display color picker supplies linear RGB fields for Apply."));
    // The viewport's occasional commands share one menu button, which the World places on its header row, so the
    // viewport keeps the height a row of buttons took. Each item presses the command button it stands for; the
    // hidden buttons stay the one place each command's state and tooltip live.
    mViewportMenuButton = new QToolButton(this);
    mViewportMenuButton->setObjectName(QStringLiteral("worldViewportMenu"));
    mViewportMenuButton->setText(QStringLiteral("Viewport"));
    mViewportMenuButton->setAccessibleName(QStringLiteral("Viewport commands"));
    mViewportMenuButton->setToolTip(VIEWPORT_MENU_TOOLTIP);
    mViewportMenuButton->setPopupMode(QToolButton::InstantPopup);
    mViewportMenuButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    mViewportMenuButton->setAutoRaise(true);
    QMenu* viewportMenu = new QMenu(mViewportMenuButton);
    viewportMenu->setToolTipsVisible(true);
    QList<QPair<QAction*, QPushButton*>> menuItems;
    for (QPushButton* button : {Open_, Refresh_, Stop_, Tint_, details})
    {
        if (button == details)
        {
            viewportMenu->addSeparator();
        }
        button->hide();
        QAction* action = viewportMenu->addAction(QString());
        action->setObjectName(button->objectName() + QStringLiteral("Action"));
        action->setCheckable(button->isCheckable());
        connect(action, &QAction::triggered, button, [button]() { button->click(); });
        menuItems.append({action, button});
    }
    connect(viewportMenu, &QMenu::aboutToShow, this, [menuItems]() {
        for (const QPair<QAction*, QPushButton*>& item : menuItems)
        {
            const QPushButton& button = *item.second;
            item.first->setText(button.text().remove(QStringLiteral(" ▸")).remove(QStringLiteral(" ▾")));
            item.first->setToolTip(button.toolTip());
            item.first->setEnabled(button.isEnabled());
            item.first->setChecked(button.isChecked());
        }
    });
    mViewportMenuButton->setMenu(viewportMenu);
    Status_ = new QLabel(
        QStringLiteral(
            "Valid World fields update the embedded viewport. The project supplies authoring/render.preview.json."),
        this);
    Status_->setObjectName(QStringLiteral("worldPreviewStatus"));
    Status_->setTextFormat(Qt::PlainText);
    Status_->setWordWrap(true);
    // The owner shows announced messages in the window's status bar (StatusAnnounced). A wrapped line here would
    // change the viewport's height with every message, and a resize cancels a held drag or terrain stroke, so the
    // label only holds the latest status for state capture.
    Status_->hide();
    layout->addWidget(Status_);
    auto* settings = new QWidget(this);
    auto* form = new QFormLayout(settings);
    Cameras_ = new QComboBox(settings);
    Cameras_->setObjectName(QStringLiteral("worldPreviewCamera"));
    Cameras_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    Cameras_->setMinimumContentsLength(12);
    Cameras_->setAccessibleName(QStringLiteral("Preview camera"));
    Cameras_->addItem(QStringLiteral("Editor camera (does not edit the world)"), QString());
    form->addRow(QStringLiteral("View through"), Cameras_);
    struct SliderSpec final
    {
        QString Name;
        QString Label;
        foundation::int32 Low, High, Value;
    };
    const auto slider = [settings, form](const SliderSpec& spec) {
        auto* control = new QSlider(Qt::Horizontal, settings);
        control->setObjectName(spec.Name);
        control->setAccessibleName(spec.Label);
        control->setRange(spec.Low, spec.High);
        control->setValue(spec.Value);
        form->addRow(spec.Label, control);
        return control;
    };
    Yaw_ = slider({QStringLiteral("worldPreviewYaw"), QStringLiteral("Orbit horizontally"), -180, 180, 25});
    Pitch_ = slider({QStringLiteral("worldPreviewPitch"), QStringLiteral("Orbit vertically"), -80, 80, 20});
    Zoom_ = new QDoubleSpinBox(settings);
    Zoom_->setObjectName(QStringLiteral("worldPreviewZoom"));
    Zoom_->setAccessibleName(QStringLiteral("Orbit distance in world units"));
    Zoom_->setDecimals(6);
    Zoom_->setRange(0.000001, 10000000);
    Zoom_->setValue(3);
    Zoom_->setToolTip(QStringLiteral("Distance from the editor camera to the point it orbits. It does not focus the "
                                     "camera's lens; set that on the World's Camera tab."));
    form->addRow(QStringLiteral("Orbit distance"), Zoom_);
    auto* fit = new QPushButton(QStringLiteral("Frame all visible objects"), settings);
    fit->setObjectName(QStringLiteral("worldPreviewFrameAll"));
    form->addRow(fit);
    Reference_ = new QCheckBox(QStringLiteral("Reference: disable culling, sorting and instancing"), settings);
    Reference_->setObjectName(QStringLiteral("worldPreviewReference"));
    form->addRow(Reference_);
    Trace_ = new QLabel(settings);
    Trace_->setObjectName(QStringLiteral("worldPreviewTrace"));
    Trace_->setTextFormat(Qt::PlainText);
    Trace_->setWordWrap(true);
    Trace_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(Trace_);
    auto* settingsScroll = new QScrollArea(this);
    settingsScroll->setWidget(settings);
    settingsScroll->setWidgetResizable(true);
    settingsScroll->setMaximumHeight(120);
    settingsScroll->setMinimumHeight(100);
    settingsScroll->setObjectName(QStringLiteral("worldPreviewSettingsScroll"));
    layout->addWidget(settingsScroll);
    settingsScroll->hide();
    connect(details, &QPushButton::toggled, this, [details, settingsScroll](bool show) {
        settingsScroll->setVisible(show);
        details->setText(show ? QStringLiteral("Camera and diagnostics ▾")
                              : QStringLiteral("Camera and diagnostics ▸"));
    });
    connect(Open_, &QPushButton::clicked, this, [this]() { (void)Refresh(true); });
    connect(Refresh_, &QPushButton::clicked, this, [this]() { (void)Refresh(false); });
    connect(Stop_, &QPushButton::clicked, this, [this]() { Stop(); });
    connect(Tint_, &QPushButton::clicked, this, [this]() {
        Q_EMIT TintRequested(Selected_, Preview_.Scene().RenderableBinding);
    });
    connect(Cameras_, &QComboBox::currentIndexChanged, this, [this]() { navigate(); });
    connect(Yaw_, &QSlider::valueChanged, this, [this](foundation::int32 value) {
        const QJsonObject state = Preview_.Navigation();
        Preview_.Navigate(-1,
                          {static_cast<foundation::float32>(value),
                           static_cast<foundation::float32>(state.value(QStringLiteral("pitch")).toDouble())},
                          static_cast<foundation::float32>(state.value(QStringLiteral("zoom")).toDouble()),
                          Reference_->isChecked());
    });
    connect(Pitch_, &QSlider::valueChanged, this, [this](foundation::int32 value) {
        const QJsonObject state = Preview_.Navigation();
        Preview_.Navigate(-1,
                          {static_cast<foundation::float32>(state.value(QStringLiteral("yaw")).toDouble()),
                           static_cast<foundation::float32>(value)},
                          static_cast<foundation::float32>(state.value(QStringLiteral("zoom")).toDouble()),
                          Reference_->isChecked());
    });
    connect(Zoom_, &QDoubleSpinBox::valueChanged, this, [this](foundation::float64 value) {
        Preview_.SetOrbitDistance(static_cast<foundation::float32>(value));
    });
    connect(Reference_, &QCheckBox::toggled, this, [this](bool isReference) {
        const QJsonObject state = Preview_.Navigation();
        Preview_.Navigate(Cameras_->currentIndex() - 1,
                          {static_cast<foundation::float32>(state.value(QStringLiteral("yaw")).toDouble()),
                           static_cast<foundation::float32>(state.value(QStringLiteral("pitch")).toDouble())},
                          static_cast<foundation::float32>(state.value(QStringLiteral("zoom")).toDouble()),
                          isReference);
    });
    connect(fit, &QPushButton::clicked, this, [this]() {
        Preview_.FrameAll();
        Cameras_->setCurrentIndex(0);
    });
    connect(&Preview_, &RenderPreview::Changed, this, &RenderPanel::ShowStatus);
    // The viewport shows the failure over its frame as well; the status bar keeps it after the frame is replaced.
    const auto announceFailure = [this](const QString& error) { Q_EMIT StatusAnnounced(error, true); };
    connect(&Preview_, &RenderPreview::Failed, this, announceFailure);
    connect(&Preview_, &RenderPreview::BuiltInViewFailed, this, announceFailure);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    // The game's images are imported onto the viewport's device; a Vulkan import must be
    // destroyed before that device, so Play ends before the device stops.
    connect(&Preview_, &RenderPreview::DeviceStopping, this, [this]() { EndPlay(); });
#endif
    connect(&Preview_, &RenderPreview::Stopped, this, [this]() {
        ++Generation_;
        Again_ = false;
        QueuedLaunch_ = false;
    });
    connect(&Preview_, &RenderPreview::NavigationChanged, this, [this]() {
        const QJsonObject state = Preview_.Navigation();
        const QSignalBlocker yaw(Yaw_);
        const QSignalBlocker pitch(Pitch_);
        const QSignalBlocker zoom(Zoom_);
        const QSignalBlocker camera(Cameras_);
        const QSignalBlocker reference(Reference_);
        Yaw_->setValue(qRound(state.value(QStringLiteral("yaw")).toDouble()));
        Pitch_->setValue(qRound(state.value(QStringLiteral("pitch")).toDouble()));
        Zoom_->setValue(state.value(QStringLiteral("distance")).toDouble());
        const foundation::int32 index = Cameras_->findData(state.value(QStringLiteral("camera")).toString());
        Cameras_->setCurrentIndex(index < 0 ? 0 : index);
        Reference_->setChecked(state.value(QStringLiteral("reference")).toBool());
        updateNavigationControls();
    });
    SetWorld({}, nullptr);
}
RenderPanel::~RenderPanel()
{
    EndPlay();
    delete Job_;
    Job_ = nullptr;
}
PlayViewportStartResult RenderPanel::BeginPlay()
{
    return BeginPlayOn(*Viewport_, Preview_);
}

PlayViewportStartResult RenderPanel::BeginPlayOn(PreviewViewport& inoutViewport, RenderPreview& inoutPreview)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mPlayUnavailableReason.clear();
    if (mIsPlaying == true)
    {
        return { .Reason = QStringLiteral("A game is already playing in this viewport.") };
    }
    // Game images are imported onto Qt's own device; the readback canvas cannot show them.
    if (PreviewViewport::GetPresentation() != ViewportPresentation::SharedDevice)
    {
        return
        {
            .Reason = QStringLiteral("Play in the viewport needs the on-screen GPU viewport; this editor shows the "
                                     "World through an offscreen copy."),
        };
    }
    // Linux: Qt's Vulkan device imports the game's memory only with VK_KHR_external_memory_fd,
    // and a viewport that fell back to the readback canvas has no Qt device to import onto.
    if (inoutViewport.CanImportHostedImages() == false)
    {
        return
        {
            .Reason = QStringLiteral("Play in the viewport needs a GPU viewport whose device can import the game's "
                                     "images (Vulkan VK_KHR_external_memory_fd); this one cannot."),
        };
    }
    // The game's frames are imported onto the edit preview's device, the one Qt samples with.
    graphics::rhi::NativeDeviceLease lease;
    if (inoutPreview.PinDevice(lease) != graphics::rhi::RasterStatus::Ready)
    {
        return
        {
            .Reason = QStringLiteral("Play in the viewport needs the World viewport's GPU device, which has not "
                                     "started yet."),
        };
    }
    graphics::rhi::NativeDeviceInfo device;
    const graphics::rhi::RasterStatus described = graphics::rhi::GetNativeDeviceInfo(lease, device);
    static_cast<void>(graphics::rhi::ReleaseNativeDevice(lease));
    if (described != graphics::rhi::RasterStatus::Ready)
    {
        return
        {
            .Reason = QStringLiteral("Play in the viewport needs the World viewport's GPU device, which is shutting "
                                     "down."),
        };
    }
    if (mPlayOrNull == nullptr)
    {
        mPlayOrNull = new PlayViewportSource(this);
        connect(mPlayOrNull, &PlayViewportSource::StateChanged, this, &RenderPanel::updatePlay);
        connect(mPlayOrNull,
                &PlayViewportSource::DebugTextReceived,
                this,
                [this](const foundation::logging::DebugUpdate& update) {
                    if (mIsPlaying == true)
                    {
                        mPlayViewportOrNull->GetDebugText().Accept(update);
                    }
                });
    }
    const foundation::float64 ratio = inoutViewport.devicePixelRatioF();
    // The game starts at the size it is shown at, so its first frames are not resized below the toolbar.
    const QSize drawable = inoutViewport.GetDrawableSize();
    const foundation::uint32 width = static_cast<foundation::uint32>(qMax(1, drawable.width()));
    const foundation::uint32 height = static_cast<foundation::uint32>(qMax(1, drawable.height()));
    // sockaddr_un paths are at most 103 bytes; keep the session's private directory parent short.
    const QString socketParent = QStringLiteral("/tmp");
    if (mPlayOrNull->Start(socketParent, device.Identity, width, height, static_cast<foundation::float32>(ratio)) ==
        false)
    {
        return { .Reason = mPlayOrNull->GetUnavailableReason() };
    }
    // A fresh hosted connection carries one game session and one view.
    inoutViewport.GetDebugText().Begin({ .Session = 1, .View = 1 });
    mPlayViewportOrNull = &inoutViewport;
    mPlayPreviewOrNull = &inoutPreview;
    mIsPlaying = true;
    inoutPreview.SetHostingPlay(true);
    PlayViewportStartResult result{ .Address = mPlayOrNull->GetChannelAddress() };
    setStatus(QStringLiteral("Starting the game in this viewport. The World stays as edited until its first "
                             "frame arrives."),
              StatusKind::Notice);
    Q_EMIT PlayStateChanged();
    return result;
#else
    static_cast<void>(inoutViewport);
    static_cast<void>(inoutPreview);
    return { .Reason = QStringLiteral("Play in the viewport needs the native GPU preview.") };
#endif
}
void RenderPanel::EndPlay() noexcept
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mIsPlaying == false)
    {
        return;
    }
    const bool wasShowingPlayFrames = IsShowingPlayFrames();
    // Cleared first: stopping the source reports a state change of its own.
    mIsPlaying = false;
    if (wasShowingPlayFrames == true)
    {
        mPlayViewportOrNull->SetPlayInput(nullptr);
        // Edit frames return; every game frame read ends through the play source.
        mPlayViewportOrNull->SetHostedFrameSource(nullptr);
    }
    mPlayPreviewOrNull->SetPresentationVisible(true);
    mPlayPreviewOrNull->SetHostingPlay(false);
    mPlayViewportOrNull->GetDebugText().End();
    mPlayViewportOrNull = nullptr;
    mPlayPreviewOrNull = nullptr;
    mPlayOrNull->Stop();
    Q_EMIT PlayStateChanged();
#endif
}
void RenderPanel::RequestPlayClose() noexcept
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mIsPlaying == true)
    {
        mPlayViewportOrNull->SuspendPlayInput();
        static_cast<void>(mPlayOrNull->GetEndpoint().SendClose());
    }
#endif
}
bool RenderPanel::IsPlaying() const noexcept
{
    return mIsPlaying;
}
bool RenderPanel::IsShowingPlayFrames() const noexcept
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    return mIsPlaying == true && &mPlayViewportOrNull->GetFrameSource() == mPlayOrNull;
#else
    return false;
#endif
}
PlayViewportSource* RenderPanel::GetPlaySourceOrNull() const noexcept
{
    return mIsPlaying == true ? mPlayOrNull : nullptr;
}
QString RenderPanel::GetPlayUnavailableReason() const
{
    return mPlayUnavailableReason;
}
void RenderPanel::SetPlayingElsewhere(bool isPlayingElsewhere)
{
    if (isPlayingElsewhere == mIsPlayingElsewhere)
    {
        return;
    }
    mIsPlayingElsewhere = isPlayingElsewhere;
    if (isPlayingElsewhere == true)
    {
        setStatus(QStringLiteral("Viewport paused for the game session. See Output for build and runtime messages."),
                  StatusKind::Notice);
        return;
    }
    if (Preview_.Running() == true)
    {
        ShowStatus();
        return;
    }
    setStatus(QStringLiteral("Viewport paused. World data is preserved."), StatusKind::Notice);
}
bool RenderPanel::IsPlayingElsewhere() const noexcept
{
    return mIsPlayingElsewhere;
}
bool RenderPanel::IsStarting() const noexcept
{
    const bool isCurrentJobLaunching = Job_ != nullptr && Job_->Generation() == Generation_ && Job_->Launch() == true;
    return isCurrentJobLaunching == true || (Again_ == true && QueuedLaunch_ == true);
}
void RenderPanel::updatePlay()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mIsPlaying == false)
    {
        return;
    }
    const PlaySourceState state = mPlayOrNull->GetState();
    if (state == PlaySourceState::Playing && &mPlayViewportOrNull->GetFrameSource() != mPlayOrNull)
    {
        // The game's first frame is pending: switching now replaces the edit image with it.
        mPlayViewportOrNull->SetHostedFrameSource(mPlayOrNull);
        mPlayViewportOrNull->SetPlayInput(&mPlayOrNull->GetEndpoint());
        // The edit preview keeps its device but stops drawing frames nobody sees.
        mPlayPreviewOrNull->SetPresentationVisible(false);
        const bool shouldCapturePointer = mPlayOrNull->GetEndpoint().ShouldForwardRelativePointer();
        setStatus(shouldCapturePointer == true
                      ? QStringLiteral("Click the Play viewport to capture the mouse. Shift+F1 releases it and "
                                       "returns focus to the editor. Shift+F6 stops the game.")
                      : QStringLiteral("Playing in the viewport. Click it to give the game the keyboard; Shift+F1 "
                                       "gives the keyboard back to the editor and Shift+F6 stops the game."),
                  StatusKind::Notice);
        Q_EMIT PlayStateChanged();
        return;
    }
    if (state == PlaySourceState::Disconnected || state == PlaySourceState::Unavailable)
    {
        const bool isRefused = state == PlaySourceState::Unavailable;
        const QString reason = isRefused == true
                                   ? mPlayOrNull->GetUnavailableReason()
                                   : QStringLiteral("The game closed its window. The World is shown as edited.");
        // Set before EndPlay reports the end, so the workspace can offer a separate window.
        mPlayUnavailableReason = isRefused == true ? reason : QString();
        EndPlay();
        setStatus(reason, StatusKind::Failure);
    }
#endif
}
void RenderPanel::SetWorld(const QString& root, const WorldDocument* world)
{
    {
        ++Generation_;
        Again_ = false;
        QueuedLaunch_ = false;
        Stop();
        Stale_.clear();
        (void)Preview_.SetScene({});
        const QSignalBlocker block(Cameras_);
        Cameras_->clear();
        Cameras_->addItem(QStringLiteral("Editor camera (does not edit the world)"), QString());
    }
    Root_ = root;
    mPresentedWorldDraft = {};
    mIsTerrainDraft = false;
    mHasPendingTerrainLoad = false;
    World_ = world;
    mShouldUseDefaultCamera = true;
    PreviewWorld_ = world == nullptr ? WorldDocument{} : *world;
    Viewport_->ClearFrame(QStringLiteral("Open a World to render it here."));
    Selected_.clear();
    Pending_ = false;
    UpdateTintAction();
    const bool loaded = world != nullptr && world->Loaded();
    Open_->setEnabled(loaded);
    // A World without an imported scene renders through project bindings or a game adapter. Projects
    // created for scene import have neither, so say what to do instead of reporting a missing asset.
    const RenderSceneSource source = world == nullptr ? RenderSceneSource::None : RenderScene::GetSource(root, *world);
    const bool isAwaitingScene =
        loaded == true && world->SceneLevel().isEmpty() == true && source == RenderSceneSource::None;
    if (source == RenderSceneSource::WorldDemo)
    {
        // Flat-colour boxes carry no surface detail; Solid's neutral material would paint them all white.
        Preview_.SetShading(PreviewShading::Albedo);
    }
    if (isAwaitingScene == true)
    {
        Viewport_->ClearFrame(QStringLiteral("This World has no scene yet. Use Import scene… to render one here."));
    }
    else if (loaded == true && world->SceneLevel().isEmpty() == true)
    {
        (void)Refresh(true);
    }
    Refresh_->setEnabled(loaded);
    if (isAwaitingScene == true)
    {
        setStatus(QStringLiteral("No scene imported yet. Import scene… cooks a scene into this World."),
                  StatusKind::Notice);
        return;
    }
    setStatus(loaded
                  ? QStringLiteral("Valid fields update the viewport; Apply commits them. Games own runtime binding.")
                  : QStringLiteral("Open a World with project render bindings to preview 3D."),
              StatusKind::Progress);
}
void RenderPanel::ShowSceneFailure(const QString& error)
{
    Viewport_->ClearFrame(QStringLiteral("Scene import failed: ") + error);
    setStatus(QStringLiteral("Scene import failed: ") + error, StatusKind::Failure);
}
bool RenderPanel::Refresh(bool launch)
{
    if (World_ == nullptr || World_->Loaded() == false)
    {
        return false;
    }
    const bool inheritedLaunch = Job_ != nullptr && Job_->Generation() == Generation_ && Job_->Launch();
    ++Generation_;
    if (Job_ != nullptr)
    {
        Again_ = true;
        QueuedLaunch_ = QueuedLaunch_ || launch || inheritedLaunch;
        return true;
    }
    setStatus(QStringLiteral("Validating World preview and assets… Editing remains available."), StatusKind::Progress);
    Job_ = new RenderLoadJob(Root_,
                             PreviewWorld_,
                             Generation_,
                             launch,
                             this,
                             Preview_.Scene().TerrainMaterials,
                             Preview_.Scene().Foliage,
                             Preview_.Scene().Humans);
    UpdateTintAction();
    Stop_->setEnabled(true);
    connect(Job_, &RenderLoadJob::Finished, this, [this]() {
        auto* finished = Job_;
        Job_ = nullptr;
        const bool isCurrent = finished->Generation() == Generation_;
        bool isAccepted = finished->Success();
        if (isCurrent == true && isAccepted == true)
        {
            const QJsonObject publishedDraft = PreviewWorld_.Draft();
            isAccepted = publish(finished->Scene(), finished->Launch());
            if (isAccepted == true)
            {
                // Device startup can stop the viewport after the CPU extraction was accepted.
                mPresentedWorldDraft = publishedDraft;
                if (finished->Generation() == Generation_)
                {
                    mPublishedWorldGeneration = Generation_;
                }
            }
        }
        else if (isCurrent == true)
        {
            // Each edit reloads the preview; a failure the user was already told about is not announced again,
            // so it does not replace the edit's own message.
            const bool isNewFailure = finished->Error() != Stale_;
            Stale_ = finished->Error();
            setStatus(Stale_ +
                          (Preview_.Running()
                               ? QStringLiteral(" Previous preview retained; latest World/assets are not represented.")
                               : QString()),
                      isNewFailure == true ? StatusKind::Failure : StatusKind::Progress);
        }
        Stop_->setEnabled(Preview_.Running());
        UpdateTintAction();
        finished->deleteLater();
        if (isCurrent == true)
        {
            mHasPendingTerrainLoad = false;
            Q_EMIT Loaded(isAccepted);
        }
        if (Again_)
        {
            const bool launchNext = QueuedLaunch_;
            Again_ = false;
            QueuedLaunch_ = false;
            (void)Refresh(launchNext);
        }
    });
    return true;
}
bool RenderPanel::publish(const RenderScene& scene, bool shouldLaunch)
{
    Stale_.clear();
    const auto selected = Preview_.Navigation().value(QStringLiteral("camera")).toString();
    {
        const QSignalBlocker block(Cameras_);
        Cameras_->clear();
        Cameras_->addItem(QStringLiteral("Editor camera (does not edit the world)"), QString());
        for (const auto& camera : scene.Cameras)
        {
            Cameras_->addItem(camera.Name + QStringLiteral(" — ") + camera.Id, camera.Id);
        }
        const foundation::int32 index = Cameras_->findData(selected);
        Cameras_->setCurrentIndex(index < 0 ? 0 : index);
    }
    // The first scene of a newly opened World looks through its default camera; later publishes
    // keep whatever the user chose, including the editor camera.
    const bool shouldUseDefaultCamera =
        mShouldUseDefaultCamera == true && selected.isEmpty() == true && scene.DefaultCamera >= 0;
    if (mHasPendingTerrainLoad == true && PreviewViewport::CanPresent() == true &&
        Preview_.Scene().Identity != scene.Identity)
    {
        Viewport_->HoldFrame();
    }
    if (Preview_.SetScene(scene) == false)
    {
        Stale_ = Preview_.Status();
        setStatus(Stale_, StatusKind::Failure);
        return false;
    }
    mShouldUseDefaultCamera = false;
    if (shouldUseDefaultCamera == true)
    {
        // Row 0 is the editor camera. SetScene re-synchronized the rows, so choose after it.
        const QSignalBlocker block(Cameras_);
        Cameras_->setCurrentIndex(scene.DefaultCamera + 1);
    }
    navigate();
    // A terrain request can inherit the initial World's launch from a queued load.
    // When the viewport cannot present, keep the validated terrain available for editing.
    if (shouldLaunch == true && (mHasPendingTerrainLoad == false || PreviewViewport::CanPresent() == true))
    {
        Q_EMIT Starting();
        if (Preview_.Start() == false)
        {
            if (mHasPendingTerrainLoad == true)
            {
                Stale_ = Preview_.Status();
                return false;
            }
            Viewport_->ClearFrame(Preview_.Status());
            Q_EMIT StatusAnnounced(Preview_.Status(), true);
        }
        return true;
    }
    if (Preview_.Running() == false)
    {
        setStatus(
            QStringLiteral(
                "Preview validated: %1 objects, %2 meshes, %3 textures, %4 cameras. Resume viewport starts rendering.")
                .arg(scene.Objects.size())
                .arg(scene.Meshes.size())
                .arg(scene.Textures.size())
                .arg(scene.Cameras.size()),
            StatusKind::Progress);
    }
    return true;
}
bool RenderPanel::IsPresentingWorld() const
{
    return World_ != nullptr && Job_ == nullptr && Stale_.isEmpty() == true && mPresentedWorldDraft == World_->Draft();
}

QString RenderPanel::GetLoadError() const
{
    return Stale_;
}
void RenderPanel::SetSelection(const QString& id, bool pending)
{
    Selected_ = id;
    Preview_.SetSelection(id);
    Pending_ = pending;
    UpdateTintAction();
}
void RenderPanel::UpdateTintAction()
{
    const auto binding = Preview_.Scene().RenderableBinding;
    const auto component = binding.value(QStringLiteral("component")).toString();
    Tint_->setEnabled(World_ != nullptr && World_->Loaded() && Selected_.isEmpty() == false && Pending_ == false &&
                      Job_ == nullptr && Stale_.isEmpty() && component.isEmpty() == false &&
                      World_->Entity(Selected_).value(QStringLiteral("components")).toObject().contains(component));
}
void RenderPanel::WorldChanged()
{
    if (World_ != nullptr)
    {
        PreviewDraft(*World_);
    }
}
QWidget* RenderPanel::TakeViewport(QWidget* parent)
{
    Viewport_->setParent(parent);
    return Viewport_;
}
void RenderPanel::PreviewDraft(const WorldDocument& draft, bool shouldStart)
{
    graphics::renderer::GiProbeGrid grid;
    if (mIsTerrainDraft == false && mPublishedWorldGeneration == Generation_ && Job_ == nullptr &&
        Stale_.isEmpty() == true && (shouldStart == false || Preview_.Running() == true) &&
        draft.SceneLevel().isEmpty() == true &&
        TryReadStandaloneProbeEdit(PreviewWorld_.Draft(), draft.Draft(), draft, Preview_.Scene(), grid) == true)
    {
        PreviewWorld_ = draft;
        Preview_.SetProbeGrid(grid);
        Preview_.SetSourceWorld(QSharedPointer<const WorldDocument>::create(draft));
        mPresentedWorldDraft = draft.Draft();
        return;
    }
    mIsTerrainDraft = false;
    mHasPendingTerrainLoad = false;
    PreviewWorld_ = draft;
    if (draft.Loaded() && draft.SceneLevel().isEmpty())
    {
        (void)Refresh(shouldStart == true || Preview_.Running() == true);
    }
}
void RenderPanel::PreviewTerrainDraft(const WorldDocument& draft)
{
    mIsTerrainDraft = true;
    mHasPendingTerrainLoad = true;
    PreviewWorld_ = draft;
    (void)Refresh(PreviewViewport::CanPresent());
}
void RenderPanel::CancelTerrainDraft() noexcept
{
    if (mIsTerrainDraft == false)
    {
        return;
    }
    mIsTerrainDraft = false;
    mHasPendingTerrainLoad = false;
    ++Generation_;
    Again_ = false;
    QueuedLaunch_ = false;
    PreviewWorld_ = World_ == nullptr ? WorldDocument{} : *World_;
}
void RenderPanel::Stop() noexcept
{
    const bool wasLoadingTerrain = mHasPendingTerrainLoad;
    // Opening a World stops a viewport that never ran; only pausing a running one is news.
    const bool wasRunning = Preview_.Running();
    CancelTerrainDraft();
    Preview_.Stop();
    ++Generation_;
    Again_ = false;
    QueuedLaunch_ = false;
    Stop_->setEnabled(false);
    Open_->setEnabled(World_ != nullptr && World_->Loaded());
    setStatus(QStringLiteral("Viewport paused. World data is preserved."),
              wasRunning == true ? StatusKind::Notice : StatusKind::Progress);
    if (wasLoadingTerrain == true)
    {
        Stale_ = QStringLiteral("Viewport paused. Resume it and refresh the terrain draft.");
        Q_EMIT Loaded(false);
    }
}
void RenderPanel::navigate()
{
    const QJsonObject state = Preview_.Navigation();
    Preview_.Navigate(Cameras_->currentIndex() - 1,
                      {static_cast<foundation::float32>(state.value(QStringLiteral("yaw")).toDouble()),
                       static_cast<foundation::float32>(state.value(QStringLiteral("pitch")).toDouble())},
                      static_cast<foundation::float32>(state.value(QStringLiteral("zoom")).toDouble()),
                      state.value(QStringLiteral("reference")).toBool());
}
void RenderPanel::updateNavigationControls()
{
    const foundation::int32 camera = Cameras_->currentIndex() - 1;
    const bool isOrbit = camera < 0;
    Yaw_->setEnabled(isOrbit);
    Pitch_->setEnabled(isOrbit);
    Zoom_->setEnabled(isOrbit);
    if (isOrbit == true)
    {
        Trace_->setText(QStringLiteral("Editor view only. F fits selection; Home fits all while preserving "
                                       "orientation. Saved cameras and transforms are unchanged."));
    }
    else if (camera < Preview_.Scene().Cameras.size())
    {
        const PreviewCamera& rig = Preview_.Scene().Cameras[camera];
        const gameplay::camera::CameraTrace& trace = rig.Trace;
        Trace_->setText(
            QStringLiteral("C0 %1 · evaluated eye (%2, %3, %4) · target %5 · reverse-Z · physical drawable aspect")
                .arg(trace.Recipe == gameplay::camera::CameraRecipe::Fixed ? QStringLiteral("fixed")
                                                                           : QStringLiteral("XY follow"))
                .arg(trace.Published.Pose.Position.X)
                .arg(trace.Published.Pose.Position.Y)
                .arg(trace.Published.Pose.Position.Z)
                .arg(rig.FollowId.isEmpty() ? QStringLiteral("None") : rig.FollowId));
    }
}
void RenderPanel::setStatus(const QString& message, StatusKind kind)
{
    Status_->setText(message);
    mViewportMenuButton->setToolTip(VIEWPORT_MENU_TOOLTIP + QStringLiteral("\n\n") + message);
    if (kind != StatusKind::Progress)
    {
        Q_EMIT StatusAnnounced(message, kind == StatusKind::Failure);
    }
}
void RenderPanel::ShowStatus()
{
    Open_->setEnabled(World_ != nullptr && World_->Loaded() && Preview_.Running() == false);
    Stop_->setEnabled(Preview_.Running() || (Job_ != nullptr && Job_->Generation() == Generation_) || Again_);
    // The playing-elsewhere label stays until the game exits.
    if (Preview_.Status().isEmpty() == false && mIsPlayingElsewhere == false)
    {
        setStatus(Preview_.Status() +
                      (Job_ != nullptr ? QStringLiteral(" Loading updated preview data; previous frame is shown.")
                                       : QString()) +
                      (Stale_.isEmpty() ? QString()
                                        : QStringLiteral(" Previous preview; latest World/assets rejected: ") + Stale_),
                  StatusKind::Progress);
    }
}
} // namespace ludus::editor
