#pragma once

#include "animation_edit.h"
#include "character_meshes.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <QPointF>
#include <QWidget>

class QPainter;

namespace ludus::editor
{
inline constexpr foundation::usize TRAIL_INTERVALS = 24;

struct AnimationFrame final
{
    foundation::uint64 Revision = 0;
    character_demo::AnimationEdit Edit;
    character_demo::EditSample Sample;
    foundation::float64 Seconds = 0;
    foundation::Array<foundation::math::Vector3> Positions;
    foundation::StaticArray<foundation::math::Vector3, TRAIL_INTERVALS + 1> Trail{};
    bool HasTrail = false;
};

/// The displayed frame owns the skin and overlays together. Only the newest request can replace it.
class AnimationPreview final : public QWidget
{
public:
    explicit AnimationPreview(QWidget& inoutParent);
    [[nodiscard]] bool Load(const QString& path);
    [[nodiscard]] character_demo::EditResult Stage(const character_demo::AnimationEdit& edit,
                                                   foundation::float64 seconds,
                                                   bool shouldTrace,
                                                   foundation::uint64& outRevision);
    [[nodiscard]] bool Present(foundation::uint64 revision);
    [[nodiscard]] const AnimationFrame& GetFrame() const noexcept;
    [[nodiscard]] QPointF Project(foundation::math::Vector3 pointWorld) const;
    [[nodiscard]] foundation::math::Vector3 UnprojectDelta(QPointF delta) const;
    void SetView(int degrees, bool shouldFrame);
    void Draw(QPainter& inoutPainter);
    void RecordPresentation();

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    [[nodiscard]] foundation::float64 scale() const;
    void refresh();
    struct Face final
    {
        foundation::usize First = 0;
        foundation::float32 Depth = 0;
    };
    character_demo::CharacterAssets mAssets;
    character_demo::EditSampler mSampler;
    character_demo::PropMesh mTool;
    foundation::Array<foundation::math::Affine3> mPalette;
    foundation::Array<Face> mFaces;
    AnimationFrame mFrame;
    AnimationFrame mCandidate;
    foundation::uint64 mRequest = 0;
    foundation::uint64 mPainted = 0;
    foundation::math::Vector3 mAcross{1, 0, 0};
    foundation::math::Vector3 mForward{0, 0, 1};
    bool mShouldFrame = false;
    QWidget* mSurfaceOrNull = nullptr;
};
} // namespace ludus::editor
