import CoreMedia
import CoreVideo
import Foundation
import VideoToolbox

/// One drawn monitor image, copied out of the readback so that no encoder or
/// viewer ever holds a GPU resource. Rows are tightly packed BGRA.
struct ViewImage {
    let pixels: Data
    let width: Int
    let height: Int
    let revision: UInt64
    let source: ViewSource
    let drawnUs: UInt64

    var isValid: Bool {
        width > 0 && width <= ViewPolicy.maximumWidth && height > 0 && height <= ViewPolicy.maximumHeight &&
            pixels.count == width * height * ViewPolicy.bytesPerPixel
    }
}

// Every iPad that runs ARKit decodes H.264 in hardware. Without frame
// reordering each picture can be shown as soon as it arrives.
// Thanks to Apple, WWDC21 session 10158, "Explore low-latency video encoding with
// VideoToolbox": https://developer.apple.com/videos/play/wwdc2021/10158/
final class ViewEncoder {
    private static let bitsPerSecond = 6_000_000
    private static let framesPerSecond: Int32 = 60
    // Keyframes follow viewer requests. This only bounds a very long shot.
    private static let maximumKeyframeInterval = 3_600

    private var session: VTCompressionSession?
    private var width = 0
    private var height = 0

    deinit { reset() }

    func reset() {
        if let session { VTCompressionSessionInvalidate(session) }
        session = nil
    }

    private func create(_ specification: [CFString: Any], _ image: ViewImage) -> VTCompressionSession? {
        let attributes: [CFString: Any] = [
            kCVPixelBufferPixelFormatTypeKey: kCVPixelFormatType_32BGRA,
            kCVPixelBufferWidthKey: image.width,
            kCVPixelBufferHeightKey: image.height,
        ]
        var created: VTCompressionSession?
        guard VTCompressionSessionCreate(
            allocator: kCFAllocatorDefault, width: Int32(image.width), height: Int32(image.height),
            codecType: kCMVideoCodecType_H264, encoderSpecification: specification as CFDictionary,
            imageBufferAttributes: attributes as CFDictionary, compressedDataAllocator: nil,
            outputCallback: nil, refcon: nil, compressionSessionOut: &created) == noErr else { return nil }
        return created
    }

    private func configure(_ image: ViewImage) -> VTCompressionSession? {
        if let session, width == image.width, height == image.height { return session }
        reset()
        // Low-latency rate control needs a hardware encoder. Virtual machines
        // and some Intel Macs fall back to the ordinary real-time encoder.
        guard let created = create([kVTVideoEncoderSpecification_EnableLowLatencyRateControl: true], image)
            ?? create([:], image) else { return nil }
        guard VTSessionSetProperty(created, key: kVTCompressionPropertyKey_AllowFrameReordering,
                                   value: kCFBooleanFalse) == noErr else {
            VTCompressionSessionInvalidate(created)
            return nil
        }
        // Encoders differ in the remaining hints they support. Each one only
        // trades quality for time, so an unsupported hint is not a failure.
        let hints: [(CFString, CFTypeRef)] = [
            (kVTCompressionPropertyKey_RealTime, kCFBooleanTrue),
            // Return each picture without waiting for the next one.
            (kVTCompressionPropertyKey_MaxFrameDelayCount, 0 as CFNumber),
            (kVTCompressionPropertyKey_ProfileLevel, kVTProfileLevel_H264_High_AutoLevel),
            (kVTCompressionPropertyKey_AverageBitRate, Self.bitsPerSecond as CFNumber),
            (kVTCompressionPropertyKey_ExpectedFrameRate, Self.framesPerSecond as CFNumber),
            (kVTCompressionPropertyKey_MaxKeyFrameInterval, Self.maximumKeyframeInterval as CFNumber),
            (kVTCompressionPropertyKey_ColorPrimaries, kCVImageBufferColorPrimaries_ITU_R_709_2),
            (kVTCompressionPropertyKey_TransferFunction, kCVImageBufferTransferFunction_sRGB),
            (kVTCompressionPropertyKey_YCbCrMatrix, kCVImageBufferYCbCrMatrix_ITU_R_709_2),
        ]
        for (key, value) in hints { VTSessionSetProperty(created, key: key, value: value) }
        VTCompressionSessionPrepareToEncodeFrames(created)
        session = created
        width = image.width
        height = image.height
        return created
    }

    private func makeBuffer(_ image: ViewImage, _ session: VTCompressionSession) -> CVPixelBuffer? {
        var buffer: CVPixelBuffer?
        guard let pool = VTCompressionSessionGetPixelBufferPool(session),
              CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &buffer) == kCVReturnSuccess,
              let buffer, CVPixelBufferLockBaseAddress(buffer, []) == kCVReturnSuccess else { return nil }
        defer { CVPixelBufferUnlockBaseAddress(buffer, []) }
        guard let base = CVPixelBufferGetBaseAddress(buffer) else { return nil }
        let stride = CVPixelBufferGetBytesPerRow(buffer)
        let row = image.width * ViewPolicy.bytesPerPixel
        guard stride >= row else { return nil }
        image.pixels.withUnsafeBytes { pixels in
            for y in 0..<image.height {
                memcpy(base + y * stride, pixels.baseAddress! + y * row, row)
            }
        }
        CVBufferSetAttachment(buffer, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_709_2, .shouldPropagate)
        CVBufferSetAttachment(buffer, kCVImageBufferTransferFunctionKey, kCVImageBufferTransferFunction_sRGB, .shouldPropagate)
        return buffer
    }

    /// Completion may run on VideoToolbox's thread. Nil means the slot produced no picture.
    func encode(_ image: ViewImage, sequence: UInt64, isKeyframe: Bool, completion: @escaping (ViewPicture?) -> Void) {
        guard image.isValid, let session = configure(image), let buffer = makeBuffer(image, session) else {
            completion(nil)
            return
        }
        let options = isKeyframe ? [kVTEncodeFrameOptionKey_ForceKeyFrame: true] as CFDictionary : nil
        let time = CMTime(value: CMTimeValue(sequence), timescale: Self.framesPerSecond)
        let status = VTCompressionSessionEncodeFrame(
            session, imageBuffer: buffer, presentationTimeStamp: time, duration: .invalid,
            frameProperties: options, infoFlagsOut: nil
        ) { status, _, sample in
            completion(status == noErr ? sample.flatMap(Self.makePicture) : nil)
        }
        if status != noErr { completion(nil) }
    }

    private static func makePicture(_ sample: CMSampleBuffer) -> ViewPicture? {
        guard CMSampleBufferDataIsReady(sample), let block = CMSampleBufferGetDataBuffer(sample) else { return nil }
        let count = CMBlockBufferGetDataLength(block)
        guard count > 0, count <= ViewPolicy.maximumPayloadBytes else { return nil }
        var units = Data(count: count)
        guard units.withUnsafeMutableBytes({
            CMBlockBufferCopyDataBytes(block, atOffset: 0, dataLength: count, destination: $0.baseAddress!)
        }) == noErr else { return nil }
        let attachments = CMSampleBufferGetSampleAttachmentsArray(sample, createIfNecessary: false) as? [[CFString: Any]]
        let isDependent = attachments?.first?[kCMSampleAttachmentKey_NotSync] as? Bool ?? false
        if isDependent { return ViewPicture(parameterSets: [], units: units) }
        guard let format = CMSampleBufferGetFormatDescription(sample) else { return nil }
        var sets: [Data] = []
        for index in 0..<2 {
            var bytes: UnsafePointer<UInt8>?
            var size = 0
            var lengthBytes: Int32 = 0
            guard CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
                format, parameterSetIndex: index, parameterSetPointerOut: &bytes, parameterSetSizeOut: &size,
                parameterSetCountOut: nil, nalUnitHeaderLengthOut: &lengthBytes) == noErr,
                let bytes, size > 0, Int(lengthBytes) == ViewPicture.unitLengthBytes else { return nil }
            sets.append(Data(bytes: bytes, count: size))
        }
        return ViewPicture(parameterSets: sets, units: units)
    }
}
