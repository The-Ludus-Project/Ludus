import CoreGraphics
import CoreVideo
import Foundation
import Metal
import QuartzCore

// Draws the newest decoded picture and reports when the display presented it.
// Waiting for a drawable happens on this queue, so a busy display can delay
// neither the picture link nor tracking.
// Thanks to Apple, Metal, "MTLDrawable.presentedTime"
// https://developer.apple.com/documentation/metal/mtldrawable/presentedtime
final class PictureSurface {
    let layer = CAMetalLayer()
    /// Called on a Metal thread with the presentation time on the pose clock.
    var shown: (ViewHeader, UInt64) -> Void = { _, _ in }

    private struct Picture {
        let header: ViewHeader
        let image: CVPixelBuffer
    }

    private let queue = DispatchQueue(label: "org.ludus.picture-surface", qos: .userInteractive)
    private let mailbox = ViewMailbox<Picture>()
    private let commands: MTLCommandQueue?
    private var textures: CVMetalTextureCache?

    init() {
        let device = MTLCreateSystemDefaultDevice()
        commands = device?.makeCommandQueue()
        layer.device = device
        layer.pixelFormat = .bgra8Unorm
        layer.colorspace = CGColorSpace(name: CGColorSpace.sRGB)
        layer.framebufferOnly = false
        layer.isOpaque = true
        layer.maximumDrawableCount = 2
        layer.contentsGravity = .resizeAspect
        if let device { CVMetalTextureCacheCreate(kCFAllocatorDefault, nil, device, nil, &textures) }
        mailbox.open()
    }

    /// Any thread. Replaces a picture that has not been drawn.
    func show(_ header: ViewHeader, _ image: CVPixelBuffer) {
        guard mailbox.put(Picture(header: header, image: image)) else { return }
        queue.async { [weak self] in
            guard let self else { return }
            self.mailbox.beginDelivery()
            if let picture = self.mailbox.take() { self.draw(picture) }
        }
    }

    private func draw(_ picture: Picture) {
        let width = CVPixelBufferGetWidth(picture.image)
        let height = CVPixelBufferGetHeight(picture.image)
        let size = CGSize(width: width, height: height)
        if layer.drawableSize != size { layer.drawableSize = size }
        var reference: CVMetalTexture?
        guard let commands, let textures,
              CVMetalTextureCacheCreateTextureFromImage(kCFAllocatorDefault, textures, picture.image, nil, .bgra8Unorm,
                                                        width, height, 0, &reference) == kCVReturnSuccess,
              let reference, let source = CVMetalTextureGetTexture(reference),
              let drawable = layer.nextDrawable(),
              drawable.texture.width == width, drawable.texture.height == height,
              let buffer = commands.makeCommandBuffer(), let blit = buffer.makeBlitCommandEncoder() else { return }
        blit.copy(from: source, to: drawable.texture)
        blit.endEncoding()
        // The GPU reads the decoder's memory until this completes.
        buffer.addCompletedHandler { _ in withExtendedLifetime((reference, picture.image)) {} }
        drawable.addPresentedHandler { [weak self] drawable in
            // Zero means the display never showed this drawable.
            guard drawable.presentedTime > 0 else { return }
            self?.shown(picture.header, UInt64(drawable.presentedTime * Double(PosePolicy.microseconds)))
        }
        buffer.present(drawable)
        buffer.commit()
    }
}
