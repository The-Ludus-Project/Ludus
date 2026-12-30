#pragma once

#include "internal/render_scene.h"
#include "internal/world_human.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <QByteArray>
#include <QCache>
#include <QImage>
#include <QList>
#include <QObject>
#include <QString>

#if !defined(Q_OS_WASM)
#    include <QThreadPool>
#endif

// Cooks and draws the pictures of hair styles away from the GUI thread.
// Contract: docs/architecture/human-character-generation.md#choose-hair-from-pictures.

namespace ludus::editor
{
/// One picture to make.
struct HumanPictureRequest final
{
    /// The person as the picture shows it (MakeHumanPictureRecipe).
    HumanRecipe Recipe;
    content::procedural::HumanHairRegion Region = content::procedural::HumanHairRegion::Scalp;
    /// DescribeHumanFiles, taken before the request. A cook that started before an edit then finishes under a key that
    /// nobody shows any more.
    QByteArray Files;
    /// Identifies the picture: requests with equal keys look the same.
    [[nodiscard]] QByteArray MakeKey() const;
};
/// A finished picture, or why there is none.
struct HumanPicture final
{
    /// Null when Problem is set.
    QImage Image;
    /// What to change when the style cannot be cooked.
    QString Problem;
};

/// The pictures of one human. One cook runs at a time, on a worker thread where the platform has one, with caches of
/// its own: the viewport's cook never waits for a picture. GUI-thread object.
class HumanPictures final : public QObject
{
    Q_OBJECT
public:
    /// @param side Pixels per side of every picture.
    HumanPictures(QObject& inoutParent, const QString& projectRoot, foundation::int32 side);
    /// Waits for the running cook, whose inputs are bounded; waiting requests are dropped.
    ~HumanPictures() override;
    HumanPictures(const HumanPictures&) = delete;
    HumanPictures& operator=(const HumanPictures&) = delete;
    /// Make these pictures in order, unless they exist; one that failed is tried again. They replace the requests that
    /// have not started.
    void Request(const QList<HumanPictureRequest>& requests);
    /// The picture of a key; null while it is not finished. Valid until the next call that is not const.
    [[nodiscard]] const HumanPicture* FindOrNull(const QByteArray& key) const;
    /// Whether a picture is being made or waits.
    [[nodiscard]] LUDUS_INLINE bool IsBusy() const noexcept
    {
        return mIsRunning == true || mWaiting.isEmpty() == false;
    }
Q_SIGNALS:
    /// A picture, or the reason why there is none, can be read with FindOrNull.
    void PictureFinished(const QByteArray& key);

private:
    void startNext();
    void finish(const QByteArray& key, const HumanPicture& picture, const WorldHumanCache& cache);

    QString mProjectRoot;
    foundation::int32 mSide;
    QList<HumanPictureRequest> mWaiting;
    QCache<QByteArray, HumanPicture> mPictures;
    /// The cook's caches between pictures: the face and skin are cooked once.
    WorldHumanCache mCache;
    bool mIsRunning = false;
#if !defined(Q_OS_WASM)
    QThreadPool mWorker;
#endif
};
} // namespace ludus::editor
