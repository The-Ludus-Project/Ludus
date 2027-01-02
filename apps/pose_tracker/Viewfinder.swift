import CoreMedia
import CoreVideo
import Foundation
import Network
import VideoToolbox
#if LUDUS_POSE_LINK_TESTS
@testable import LudusPoseHost
#endif

/// Turns one access unit into an image. Completion may run on any thread.
protocol ViewDecoding: AnyObject {
    func decode(_ picture: ViewPicture, width: Int, height: Int, completion: @escaping (CVPixelBuffer?) -> Void)
    func reset()
}

// Thanks to Apple, VideoToolbox, "VTDecompressionSession"
// https://developer.apple.com/documentation/videotoolbox/vtdecompressionsession
final class ViewDecoder: ViewDecoding {
    private var session: VTDecompressionSession?
    private var format: CMVideoFormatDescription?
    private var parameterSets: [Data] = []

    deinit { reset() }

    func reset() {
        if let session { VTDecompressionSessionInvalidate(session) }
        session = nil
        format = nil
        parameterSets = []
    }

    private func configure(_ sets: [Data], width: Int, height: Int) -> Bool {
        if session != nil, sets == parameterSets { return true }
        reset()
        guard sets.count == 2 else { return false }
        var created: CMFormatDescription?
        let status = sets[0].withUnsafeBytes { first in
            sets[1].withUnsafeBytes { second -> OSStatus in
                let pointers = [first.bindMemory(to: UInt8.self).baseAddress!, second.bindMemory(to: UInt8.self).baseAddress!]
                return CMVideoFormatDescriptionCreateFromH264ParameterSets(
                    allocator: kCFAllocatorDefault, parameterSetCount: 2, parameterSetPointers: pointers,
                    parameterSetSizes: [first.count, second.count],
                    nalUnitHeaderLength: Int32(ViewPicture.unitLengthBytes), formatDescriptionOut: &created)
            }
        }
        // The stream must decode to the size the record announced and admitted.
        guard status == noErr, let created else { return false }
        let size = CMVideoFormatDescriptionGetDimensions(created)
        guard Int(size.width) == width, Int(size.height) == height else { return false }
        let attributes: [CFString: Any] = [
            kCVPixelBufferPixelFormatTypeKey: kCVPixelFormatType_32BGRA,
            kCVPixelBufferMetalCompatibilityKey: true,
            kCVPixelBufferIOSurfacePropertiesKey: [CFString: Any](),
        ]
        var opened: VTDecompressionSession?
        guard VTDecompressionSessionCreate(allocator: kCFAllocatorDefault, formatDescription: created,
                                           decoderSpecification: nil, imageBufferAttributes: attributes as CFDictionary,
                                           outputCallback: nil, decompressionSessionOut: &opened) == noErr,
              let opened else { return false }
        VTSessionSetProperty(opened, key: kVTDecompressionPropertyKey_RealTime, value: kCFBooleanTrue)
        session = opened
        format = created
        parameterSets = sets
        return true
    }

    private func makeSample(_ units: Data) -> CMSampleBuffer? {
        var block: CMBlockBuffer?
        guard CMBlockBufferCreateWithMemoryBlock(
                allocator: kCFAllocatorDefault, memoryBlock: nil, blockLength: units.count,
                blockAllocator: kCFAllocatorDefault, customBlockSource: nil, offsetToData: 0,
                dataLength: units.count, flags: kCMBlockBufferAssureMemoryNowFlag, blockBufferOut: &block) == noErr,
              let block, units.withUnsafeBytes({
                  CMBlockBufferReplaceDataBytes(with: $0.baseAddress!, blockBuffer: block, offsetIntoDestination: 0,
                                                dataLength: units.count)
              }) == noErr else { return nil }
        var sample: CMSampleBuffer?
        var size = units.count
        guard CMSampleBufferCreateReady(allocator: kCFAllocatorDefault, dataBuffer: block, formatDescription: format,
                                        sampleCount: 1, sampleTimingEntryCount: 0, sampleTimingArray: nil,
                                        sampleSizeEntryCount: 1, sampleSizeArray: &size,
                                        sampleBufferOut: &sample) == noErr else { return nil }
        return sample
    }

    func decode(_ picture: ViewPicture, width: Int, height: Int, completion: @escaping (CVPixelBuffer?) -> Void) {
        guard picture.parameterSets.isEmpty || configure(picture.parameterSets, width: width, height: height),
              let session, let sample = makeSample(picture.units) else { completion(nil); return }
        let status = VTDecompressionSessionDecodeFrame(
            session, sampleBuffer: sample, flags: [._EnableAsynchronousDecompression], infoFlagsOut: nil
        ) { status, _, image, _, _ in
            completion(status == noErr ? image : nil)
        }
        // VideoToolbox does not call the handler for a frame it refuses outright.
        if status != noErr { completion(nil) }
    }
}

/// The iPad end of the picture link. It watches one camera of one paired Mac and
/// can send nothing but receipts. All state lives on its serial queue, apart
/// from the pose link, so no picture work delays a pose.
final class Viewfinder {
    struct State: Equatable {
        var status = ViewReceiver.Status.waiting
        var message = "Waiting for the Mac picture…"
        var detail = ""
    }

    private struct Target {
        let endpoint: NWEndpoint
        let key: String
        let generation: UInt64
    }

    private struct Timing {
        let sequence: UInt64
        let receivedUs: UInt64
        let decodedUs: UInt64
    }

    /// Both callbacks run on the viewfinder's queue.
    var changed: (State) -> Void = { _ in }
    var onPicture: (ViewHeader, CVPixelBuffer) -> Void = { _, _ in }
    private(set) var state = State()

    private let queue: DispatchQueue
    private let decoder: ViewDecoding
    private var target: Target?
    private var link: PoseLink?
    private var receiver = ViewReceiver(generation: 0)
    private var camera = ""
    private var refusal: String?
    private var isTurnedOff = false
    private var attempts = 0
    private var hasPicture = false
    private var isAdmitted = false
    private var lastRecordUs: UInt64 = 0
    private var decoding: [(sequence: UInt64, startUs: UInt64)] = []
    private var decoderEpoch = 0
    private var timings: [Timing] = []
    private var shown: ViewReceipt.Shown?

    init(queue: DispatchQueue, decoder: ViewDecoding = ViewDecoder()) {
        self.queue = queue
        self.decoder = decoder
    }

    func start(_ offer: ViewOffer, generation: UInt64) {
        start(endpoint: offer.endpoint, key: offer.key, generation: generation)
    }

    func start(endpoint: NWEndpoint, key: String, generation: UInt64) {
        queue.async { [self] in
            retire()
            target = Target(endpoint: endpoint, key: key, generation: generation)
            connect()
            checkTimer(for: generation)
        }
    }

    func stop() {
        queue.async { [self] in retire() }
    }

    /// Report when a picture reached the screen, on the iPad's monotonic clock.
    func didShow(_ header: ViewHeader, displayedUs: UInt64) {
        queue.async { [self] in
            guard target?.generation == header.generation,
                  let timing = timings.first(where: { $0.sequence == header.sequence }) else { return }
            let time = max(displayedUs, timing.decodedUs)
            guard receiver.show(header, displayedUs: time) else { return }
            hasPicture = true
            shown = .init(sequence: header.sequence, receivedUs: timing.receivedUs, decodedUs: timing.decodedUs,
                          displayedUs: time)
            state.detail = "\(camera) · World revision \(header.revision) · \(header.width) × \(header.height)"
            refresh()
        }
    }

    private func retire() {
        target = nil
        let previous = link
        link = nil
        previous?.close()
        refusal = nil
        isTurnedOff = false
        attempts = 0
        hasPicture = false
        resetDecoder()
        state = State()
    }

    private func resetDecoder() {
        decoder.reset()
        decoderEpoch += 1
        decoding.removeAll()
        timings.removeAll()
        shown = nil
    }

    private func connect() {
        guard let target, refusal == nil,
              let parameters = PosePolicy.parameters(key: target.key, identity: ViewOffer.identity) else { return }
        let peer = PoseLink(NWConnection(to: target.endpoint, using: parameters))
        link = peer
        receiver = ViewReceiver(generation: target.generation)
        resetDecoder()
        isAdmitted = false
        lastRecordUs = PosePolicy.now()
        peer.onReady = { [weak self, weak peer] in
            guard let self, let peer, self.link === peer else { return }
            peer.send(ViewHello(generation: target.generation))
            peer.receive(ViewWelcome.self) { [weak self, weak peer] welcome in
                guard let self, let peer, self.link === peer else { return }
                self.isTurnedOff = welcome.refusal == ViewRefusal.off.rawValue
                if self.isTurnedOff { peer.close(); return }
                if let repair = welcome.repair {
                    self.refusal = repair
                    peer.close()
                    self.refresh()
                    return
                }
                self.camera = welcome.camera
                self.isAdmitted = true
                self.lastRecordUs = PosePolicy.now()
                self.attempts = 0
                self.receive(from: peer)
            }
        }
        peer.onEnd = { [weak self, weak peer] in
            guard let self, let peer, self.link === peer else { return }
            self.link = nil
            if case .tls = peer.failure {
                self.refusal = "The Mac rejected this viewfinder. Choose Pair iPad on the Mac and scan again."
            }
            self.refresh()
            self.retry()
        }
        peer.start(on: queue)
    }

    // The Mac can withdraw and restore the picture, or drop a viewer that
    // stopped responding. Keep trying slowly while the pose is shared.
    private func retry() {
        guard let target, refusal == nil else { return }
        let delay = isTurnedOff ? 1_000 : min(4_000, 250 << min(attempts, 4))
        attempts += 1
        queue.asyncAfter(deadline: .now() + .milliseconds(delay)) { [weak self] in
            guard let self, self.target?.generation == target.generation, self.link == nil else { return }
            self.connect()
        }
    }

    private func receive(from peer: PoseLink) {
        peer.read(ViewHeader.bytes) { [weak self, weak peer] bytes in
            guard let self, let peer, self.link === peer else { return }
            guard let header = ViewHeader(bytes) else { peer.close(); return }
            peer.read(Int(header.payloadBytes)) { [weak self, weak peer] payload in
                guard let self, let peer, self.link === peer else { return }
                self.lastRecordUs = PosePolicy.now()
                self.admit(header, payload, from: peer)
                if !peer.isClosed { self.receive(from: peer) }
            }
        }
    }

    private func admit(_ header: ViewHeader, _ payload: Data, from peer: PoseLink) {
        switch receiver.receive(header) {
        case .close:
            peer.close()
        case .skip:
            acknowledge(header.sequence, needsKeyframe: true)
        case .decode:
            guard let picture = ViewPicture(payload, isKeyframe: header.isKeyframe) else { peer.close(); return }
            let receivedUs = PosePolicy.now()
            let epoch = decoderEpoch
            decoding.append((header.sequence, receivedUs))
            decoder.decode(picture, width: Int(header.width), height: Int(header.height)) { [weak self] image in
                guard let self else { return }
                self.queue.async { self.finish(header, image, receivedUs: receivedUs, epoch: epoch) }
            }
        }
    }

    private func finish(_ header: ViewHeader, _ image: CVPixelBuffer?, receivedUs: UInt64, epoch: Int) {
        // A reset already acknowledged everything the earlier decoder held.
        // Acknowledge once even if the decoder both returns and reports an error.
        guard epoch == decoderEpoch,
              let index = decoding.firstIndex(where: { $0.sequence == header.sequence }) else { return }
        decoding.remove(at: index)
        guard let image else {
            receiver.loseDecoder()
            acknowledge(header.sequence, needsKeyframe: true)
            return
        }
        timings.append(Timing(sequence: header.sequence, receivedUs: receivedUs, decodedUs: PosePolicy.now()))
        if timings.count > 2 * ViewPolicy.window { timings.removeFirst() }
        acknowledge(header.sequence, needsKeyframe: receiver.needsKeyframe)
        onPicture(header, image)
    }

    private func acknowledge(_ sequence: UInt64, needsKeyframe: Bool) {
        link?.send(ViewReceipt(sequence: sequence, needsKeyframe: needsKeyframe, shown: shown))
        shown = nil
    }

    private func checkTimer(for generation: UInt64) {
        queue.asyncAfter(deadline: .now() + .milliseconds(ViewPolicy.serviceMilliseconds)) { [weak self] in
            guard let self, self.target?.generation == generation else { return }
            // A stuck decoder must not hold the host's window. Replace it, free
            // the window and continue at the next complete picture.
            if let oldest = self.decoding.first, PosePolicy.now() - oldest.startUs >= ViewPolicy.stallUs {
                let held = self.decoding
                self.resetDecoder()
                self.receiver.loseDecoder()
                for entry in held { self.acknowledge(entry.sequence, needsKeyframe: true) }
            }
            // A viewer sends nothing unprompted, so it cannot notice a dead path
            // by itself. This also limits an unanswered connection attempt.
            let limit = self.isAdmitted ? ViewPolicy.expiryUs : ViewPolicy.connectionUs
            if PosePolicy.now() - self.lastRecordUs >= limit { self.link?.close() }
            self.refresh()
            self.checkTimer(for: generation)
        }
    }

    private func refresh() {
        guard target != nil else { return }
        var next = state
        next.status = receiver.status(now: PosePolicy.now())
        // The last picture stays visible while a replacement connection starts.
        if next.status == .waiting, hasPicture { next.status = .stalled }
        if let refusal {
            next.message = refusal
        } else if isTurnedOff {
            next.message = ViewRefusal.off.trackerRepair
        } else {
            switch next.status {
            case .waiting:
                next.message = attempts < 3 ? "Waiting for the Mac picture…"
                    : "Cannot reach the Mac picture. Keep the iPad close to the Mac. Tracking continues."
            case .live: next.message = "Live"
            case .paused: next.message = "Shot paused. Calibrate or resume on the Mac."
            case .stalled: next.message = "Picture stalled. Tracking continues."
            }
        }
        guard next != state else { return }
        state = next
        changed(next)
    }
}
