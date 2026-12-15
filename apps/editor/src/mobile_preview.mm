#include "internal/mobile_preview.h"

#include "../../mobile/play_session.hpp"
#include "metal_play.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QLabel>
#include <QPixmap>
#include <QScrollArea>
#include <QTemporaryDir>
#include <QTextStream>

namespace ludus::editor
{
namespace
{
using namespace ludus::mobile;
using foundation::int32;
using foundation::usize;
// Fixed reference canvas for the iPad landscape pair. UIKit chrome and
// device-specific safe areas are outside the reference render.
constexpr int32 WIDTH_PIXEL = 2420;
constexpr int32 HEIGHT_PIXEL = 1668;
constexpr float32 SCALE = 2;
constexpr uint32 SAVED_SCORE = 2;

bool RenderRoute(const presentation::PlayFrame& frame, QImage& outImage) noexcept
{
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    NSURL* url = [NSURL fileURLWithPath:@LUDUS_ROUTE_LIBRARY];
    id<MTLLibrary> library = [device newLibraryWithURL:url error:nullptr];
    if (library == nil)
    {
        return false;
    }
    MTLRenderPipelineDescriptor* description = [[MTLRenderPipelineDescriptor alloc] init];
    description.vertexFunction = [library newFunctionWithName:@"playVertex"];
    description.fragmentFunction = [library newFunctionWithName:@"playFragment"];
    description.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    if (description.vertexFunction == nil || description.fragmentFunction == nil)
    {
        return false;
    }
    id<MTLRenderPipelineState> pipeline = [device newRenderPipelineStateWithDescriptor:description error:nullptr];
    MTLTextureDescriptor* target = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                      width:WIDTH_PIXEL
                                                                                     height:HEIGHT_PIXEL
                                                                                  mipmapped:NO];
    target.storageMode = MTLStorageModeShared;
    target.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> texture = [device newTextureWithDescriptor:target];
    if (pipeline == nil || texture == nil)
    {
        return false;
    }
    MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
    presentation::ConfigurePlayAttachment(pass.colorAttachments[0], texture);
    id<MTLCommandQueue> queue = [device newCommandQueue];
    id<MTLCommandBuffer> command = [queue commandBuffer];
    id<MTLRenderCommandEncoder> encoder = [command renderCommandEncoderWithDescriptor:pass];
    if (encoder == nil)
    {
        return false;
    }
    presentation::EncodePlayFrame(encoder, pipeline, frame);
    [encoder endEncoding];
    [command commit];
    [command waitUntilCompleted];
    if (command.status != MTLCommandBufferStatusCompleted)
    {
        return false;
    }
    outImage = QImage(WIDTH_PIXEL, HEIGHT_PIXEL, QImage::Format_ARGB32);
    if (outImage.isNull() == true)
    {
        return false;
    }
    [texture getBytes:outImage.bits()
          bytesPerRow:static_cast<NSUInteger>(outImage.bytesPerLine())
           fromRegion:MTLRegionMake2D(0, 0, WIDTH_PIXEL, HEIGHT_PIXEL)
          mipmapLevel:0];
    return true;
}

bool LoadRoute(const QByteArray& bytes, const QTemporaryDir& saves, PlaySession& outSession)
{
    if (bytes.isEmpty() == true || static_cast<usize>(bytes.size()) > MAX_PLAY_PACK_BYTES)
    {
        return false;
    }
    const filesystem::MemoryEntry entry{
        PLAY_PACK_NAME,
        {reinterpret_cast<const foundation::uint8*>(bytes.constData()), static_cast<usize>(bytes.size())}};
    filesystem::ProviderHandle package;
    if (saves.isValid() == false || filesystem::CreateMemoryProvider({&entry, 1}, package).Succeeded() == false)
    {
        return false;
    }
    const QByteArray path = saves.path().toUtf8();
    const PlayRoots roots{{path.constData(), static_cast<usize>(path.size())}, {}};
    PlayStorage storage;
    return storage.Mount(package, roots).Succeeded() == true &&
           storage.SaveScore(SAVED_SCORE).Outcome.Succeeded() == true && outSession.Open(package, roots) == true;
}
} // namespace

int RunMobilePreview(const QStringList& arguments)
{
    QTextStream errors(stderr);
    if (arguments.size() < 1 || arguments.size() > 2)
    {
        errors << QStringLiteral("Use --preview-mobile-route PACK_DIRECTORY [NEW_IMAGE.png]\n");
        return 2;
    }
    QFile pack(QDir(arguments.front()).filePath(QString::fromLatin1(PLAY_PACK_NAME)));
    QTemporaryDir saves;
    PlaySession session([](const PlayRecord&) noexcept {}, {}, audio::Mode::Offline);
    const QByteArray bytes =
        pack.open(QIODevice::ReadOnly) == true ? pack.read(static_cast<qint64>(MAX_PLAY_PACK_BYTES) + 1) : QByteArray{};
    if (LoadRoute(bytes, saves, session) == false)
    {
        errors << QStringLiteral("Cannot load %1. Rebuild ludus_mobile_play_pack and check temporary storage.\n")
                      .arg(pack.fileName());
        return 1;
    }
    session.SetGeometry({ .WidthPixel = WIDTH_PIXEL, .HeightPixel = HEIGHT_PIXEL, .Scale = SCALE, .Surface = 1 });
    session.Advance(0);
    const presentation::PlayFrame& frame = session.BuildFrame();
    QImage image;
    if (frame.DrawCount == 0 || RenderRoute(frame, image) == false)
    {
        errors << QStringLiteral(
            "Cannot render the route. Rebuild the preview and use a Mac with shared Metal textures.\n");
        return 1;
    }
    const QString label = QStringLiteral("Ludus Editor | M5 route | macOS Metal | %1 x %2 | %3 draws | score %4")
                              .arg(WIDTH_PIXEL)
                              .arg(HEIGHT_PIXEL)
                              .arg(frame.DrawCount)
                              .arg(SAVED_SCORE);
    image.setText(QStringLiteral("Title"), label);
    image.setText(QStringLiteral("Pack SHA256"),
                  QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()));
    if (arguments.size() == 2)
    {
        QFile output(arguments.back());
        if (output.open(QIODevice::WriteOnly | QIODevice::NewOnly) == false || image.save(&output, "PNG") == false ||
            output.flush() == false)
        {
            errors << QStringLiteral("Cannot save %1. Choose a new filename in a writable directory with free space.\n")
                          .arg(output.fileName());
            return 1;
        }
        return 0;
    }
    QScrollArea viewer;
    QLabel canvas;
    canvas.setPixmap(QPixmap::fromImage(image));
    viewer.setWidget(&canvas);
    viewer.setWindowTitle(label);
    viewer.showMaximized();
    const int result = QApplication::exec();
    (void)viewer.takeWidget();
    return result;
}
} // namespace ludus::editor
