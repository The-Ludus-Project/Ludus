#include "internal/human_pictures.h"
#include "internal/human_picture.h"
#include "internal/world_human_cook.h"

#include <QJsonDocument>
#include <QTimer>

namespace ludus::editor
{
using namespace foundation;

namespace
{
/// Pictures kept, so that returning to an earlier dye or region shows them at once. More than the styles of a library.
constexpr qsizetype MAX_PICTURES = 96;
/// Entity key of the one human in a picture's scene.
const QString PICTURE_HUMAN = QStringLiteral("picture");

struct PictureResult final
{
    HumanPicture Picture;
    WorldHumanCache Cache;
};

PictureResult
MakePicture(const QString& projectRoot, const HumanPictureRequest& request, const WorldHumanCache& cache, int32 side)
{
    PictureResult result;
    result.Cache = cache;
    RenderScene scene;
    QByteArray identity;
    const HumanPlacement placement{ .Id = PICTURE_HUMAN, .Name = {}, .Recipe = request.Recipe, .HumanToWorld = {} };
    if (AppendHumanToScene(projectRoot, placement, cache, scene, identity, result.Picture.Problem) == false)
    {
        return result;
    }
    result.Cache = scene.Humans;
    result.Picture.Image = DrawHumanPicture(scene, request.Region, side);
    if (result.Picture.Image.isNull() == true)
    {
        result.Picture.Problem = QStringLiteral("The picture could not be drawn. Free memory, then open it again.");
    }
    return result;
}
} // namespace

QByteArray HumanPictureRequest::MakeKey() const
{
    return Files + QByteArray::number(static_cast<int32>(Region)) +
           QJsonDocument(MakeHumanComponent(Recipe)).toJson(QJsonDocument::Compact);
}

HumanPictures::HumanPictures(QObject& inoutParent, const QString& projectRoot, int32 side)
    : QObject(&inoutParent), mProjectRoot(projectRoot), mSide(side), mPictures(MAX_PICTURES)
{
#if !defined(Q_OS_WASM)
    mWorker.setMaxThreadCount(1);
    mWorker.setObjectName(QStringLiteral("humanPictures"));
    mWorker.setThreadPriority(QThread::LowPriority);
#endif
}

HumanPictures::~HumanPictures()
{
#if !defined(Q_OS_WASM)
    mWorker.waitForDone();
#endif
}

void HumanPictures::Request(const QList<HumanPictureRequest>& requests)
{
    mWaiting.clear();
    for (const HumanPictureRequest& request : requests)
    {
        // A failure is tried again: the file it names may be back.
        const HumanPicture* pictureOrNull = FindOrNull(request.MakeKey());
        if (pictureOrNull == nullptr || pictureOrNull->Image.isNull() == true)
        {
            mWaiting.append(request);
        }
    }
    startNext();
}

const HumanPicture* HumanPictures::FindOrNull(const QByteArray& key) const
{
    return mPictures.object(key);
}

void HumanPictures::startNext()
{
    if (mIsRunning == true || mWaiting.isEmpty() == true)
    {
        return;
    }
    const HumanPictureRequest request = mWaiting.takeFirst();
    mIsRunning = true;
    const auto make = [this, root = mProjectRoot, request, cache = mCache, side = mSide]() {
        const PictureResult result = MakePicture(root, request, cache, side);
        // The destructor waits for this worker, and Qt drops the call once the object is gone.
        QMetaObject::invokeMethod(
            this,
            [this, key = request.MakeKey(), result]() { finish(key, result.Picture, result.Cache); },
            Qt::QueuedConnection);
    };
#if defined(Q_OS_WASM)
    // One thread: a picture per event-loop turn, so that input stays in between.
    QTimer::singleShot(0, this, make);
#else
    mWorker.start(make);
#endif
}

void HumanPictures::finish(const QByteArray& key, const HumanPicture& picture, const WorldHumanCache& cache)
{
    mIsRunning = false;
    mCache = cache;
    // The running picture may have been requested again meanwhile.
    mWaiting.removeIf([&key](const HumanPictureRequest& request) { return request.MakeKey() == key; });
    static_cast<void>(mPictures.insert(key, new HumanPicture(picture)));
    Q_EMIT PictureFinished(key);
    startNext();
}
} // namespace ludus::editor
