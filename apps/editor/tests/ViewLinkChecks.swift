import CoreGraphics
import CoreVideo
import Foundation
import ImageIO
import Network
import UniformTypeIdentifiers
@testable import LudusPoseHost

// The Mac picture link and the iPad viewfinder over loopback TLS, with the real
// H.264 encoder and decoder. A relay between them delays, pauses or cuts the
// connection. Pass a directory in LUDUS_VIEW_EVIDENCE to keep matched views.
enum ViewLinkChecks {
    private static let width = 640
    private static let height = 360

    private static func wait(_ label: String, seconds: Double = 8, until ready: () -> Bool) {
        let deadline = Date().addingTimeInterval(seconds)
        while !ready() {
            if Date() >= deadline {
                print("Timeout: \(label)")
                exit(1)
            }
            RunLoop.main.run(until: Date().addingTimeInterval(0.005))
        }
    }

    private static func rest(_ seconds: Double) { RunLoop.main.run(until: Date().addingTimeInterval(seconds)) }

    /// A corner-coded room with one bright subject. Reject flips, crops and stale shots.
    private static func draw(_ subjectX: Int) -> Data {
        var pixels = Data(count: width * height * ViewPolicy.bytesPerPixel)
        pixels.withUnsafeMutableBytes { (bytes: UnsafeMutableRawBufferPointer) in
            for y in 0..<height {
                for x in 0..<width {
                    var color: (UInt8, UInt8, UInt8) = (UInt8(40 + 80 * x / width), 60, UInt8(40 + 80 * y / height))
                    if x < 80 && y < 80 { color = (20, 20, 220) }
                    if x >= width - 80 && y < 80 { color = (20, 200, 20) }
                    if x < 80 && y >= height - 80 { color = (220, 40, 20) }
                    if abs(x - subjectX) < 30 && abs(y - height / 2) < 50 { color = (230, 230, 230) }
                    let offset = (y * width + x) * ViewPolicy.bytesPerPixel
                    bytes[offset] = color.0
                    bytes[offset + 1] = color.1
                    bytes[offset + 2] = color.2
                    bytes[offset + 3] = 255
                }
            }
        }
        return pixels
    }

    private static func makeImage(_ pixels: Data, revision: UInt64, isTracked: Bool = true) -> ViewImage {
        let now = PosePolicy.now()
        let source = isTracked ? ViewSource(captureUs: now - 20_000, ageUs: 15_000, extractedUs: now - 5_000) : ViewSource()
        return ViewImage(pixels: pixels, width: width, height: height, revision: revision, source: source, drawnUs: now)
    }

    private static func copyPixels(_ buffer: CVPixelBuffer) -> Data {
        CVPixelBufferLockBaseAddress(buffer, .readOnly)
        defer { CVPixelBufferUnlockBaseAddress(buffer, .readOnly) }
        let base = CVPixelBufferGetBaseAddress(buffer)!
        let stride = CVPixelBufferGetBytesPerRow(buffer)
        var pixels = Data()
        for y in 0..<CVPixelBufferGetHeight(buffer) {
            pixels.append((base + y * stride).assumingMemoryBound(to: UInt8.self),
                          count: CVPixelBufferGetWidth(buffer) * ViewPolicy.bytesPerPixel)
        }
        return pixels
    }

    private static func meanError(_ left: Data, _ right: Data) -> Double {
        guard left.count == right.count, !left.isEmpty else { return .infinity }
        var total = 0
        left.withUnsafeBytes { (left: UnsafeRawBufferPointer) in
            right.withUnsafeBytes { (right: UnsafeRawBufferPointer) in
                for index in 0..<left.count where index % ViewPolicy.bytesPerPixel != 3 {
                    total += abs(Int(left[index]) - Int(right[index]))
                }
            }
        }
        return Double(total) / Double(left.count * 3 / 4)
    }

    private static func save(_ pixels: Data, _ name: String) {
        guard let directory = ProcessInfo.processInfo.environment["LUDUS_VIEW_EVIDENCE"] else { return }
        let url = URL(fileURLWithPath: directory).appendingPathComponent(name)
        let info = CGBitmapInfo.byteOrder32Little.rawValue | CGImageAlphaInfo.noneSkipFirst.rawValue
        guard let provider = CGDataProvider(data: pixels as CFData),
              let image = CGImage(width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 32,
                                  bytesPerRow: width * ViewPolicy.bytesPerPixel,
                                  space: CGColorSpace(name: CGColorSpace.sRGB)!,
                                  bitmapInfo: CGBitmapInfo(rawValue: info), provider: provider, decode: nil,
                                  shouldInterpolate: false, intent: .defaultIntent),
              let destination = CGImageDestinationCreateWithURL(url as CFURL, UTType.png.identifier as CFString, 1, nil)
        else { fatalError("cannot save \(name)") }
        CGImageDestinationAddImage(destination, image, nil)
        precondition(CGImageDestinationFinalize(destination), "cannot save \(name)")
    }

    /// Byte relay. Holding it back imitates a slow or lost network, which TCP
    /// turns into delay. Cutting it imitates a disconnection.
    private final class Relay {
        private let listener: NWListener
        private let target: NWEndpoint
        private var pairs: [(NWConnection, NWConnection)] = []
        var port: UInt16? { listener.port?.rawValue }
        var delay = 0.0
        var isPaused = false
        private var held: [() -> Void] = []

        init(to port: UInt16) {
            target = .hostPort(host: "127.0.0.1", port: NWEndpoint.Port(rawValue: port)!)
            listener = try! NWListener(using: .tcp)
            listener.newConnectionHandler = { [weak self] incoming in
                guard let self else { return }
                let outgoing = NWConnection(to: self.target, using: .tcp)
                self.pairs.append((incoming, outgoing))
                incoming.start(queue: .main)
                outgoing.start(queue: .main)
                self.forward(incoming, outgoing)
                self.forward(outgoing, incoming)
            }
            listener.start(queue: .main)
        }

        private func forward(_ source: NWConnection, _ sink: NWConnection) {
            source.receive(minimumIncompleteLength: 1, maximumLength: 65_536) { [weak self] data, _, isComplete, error in
                guard let self else { return }
                guard let data, error == nil else {
                    if isComplete || error != nil { sink.cancel() }
                    return
                }
                // Read on only after delivery, so a pause also fills the socket buffers.
                let deliver = {
                    sink.send(content: data, completion: .idempotent)
                    self.forward(source, sink)
                }
                if self.isPaused { self.held.append(deliver); return }
                if self.delay == 0 { deliver(); return }
                DispatchQueue.main.asyncAfter(deadline: .now() + self.delay, execute: deliver)
            }
        }

        func resume() {
            isPaused = false
            let waiting = held
            held = []
            for deliver in waiting { deliver() }
        }

        func cut() {
            held = []
            for (left, right) in pairs { left.forceCancel(); right.forceCancel() }
            pairs = []
        }

        func stop() { listener.cancel(); cut() }
    }

    /// Wraps the real decoder to stall or fail on demand. Used on the viewer's queue.
    private final class FaultyDecoder: ViewDecoding {
        private let decoder = ViewDecoder()
        private let lock = NSLock()
        private var fault = Fault.none
        enum Fault { case none, stall, fail }

        func set(_ next: Fault) { lock.lock(); fault = next; lock.unlock() }
        private func current() -> Fault { lock.lock(); defer { lock.unlock() }; return fault }

        func decode(_ picture: ViewPicture, width: Int, height: Int, completion: @escaping (CVPixelBuffer?) -> Void) {
            switch current() {
            case .none: decoder.decode(picture, width: width, height: height, completion: completion)
            case .stall: break
            case .fail: completion(nil)
            }
        }

        func reset() { decoder.reset() }
    }

    /// The viewfinder with a screen that shows every picture one refresh later.
    private final class Viewer {
        let decoder = FaultyDecoder()
        let viewfinder: Viewfinder
        var state = Viewfinder.State()
        var last: (header: ViewHeader, pixels: Data)?

        init() {
            viewfinder = Viewfinder(queue: DispatchQueue(label: "test-viewfinder"), decoder: decoder)
            viewfinder.changed = { [weak self] state in DispatchQueue.main.async { self?.state = state } }
            viewfinder.onPicture = { [weak self] header, image in
                let pixels = ViewLinkChecks.copyPixels(image)
                self?.viewfinder.didShow(header, displayedUs: PosePolicy.now() + 8_000)
                DispatchQueue.main.async { self?.last = (header, pixels) }
            }
        }

        func start(_ key: String, port: UInt16, generation: UInt64) {
            viewfinder.start(endpoint: .hostPort(host: "127.0.0.1", port: NWEndpoint.Port(rawValue: port)!),
                             key: key, generation: generation)
        }
    }

    /// Watches the Editor for the loopback journey and keeps its last live
    /// picture beside the Editor's own image when evidence is requested.
    static func makeEvidenceViewer() -> Viewfinder {
        let viewfinder = Viewfinder(queue: DispatchQueue(label: "test-evidence-viewfinder"))
        viewfinder.onPicture = { [weak viewfinder] header, image in
            viewfinder?.didShow(header, displayedUs: PosePolicy.now() + 8_000)
            if header.width == width, header.height == height { save(copyPixels(image), "ipad.png") }
        }
        return viewfinder
    }

    private static func makeOffer() -> ViewOffer {
        PairingOffer(identifier: UUID(), key: String(repeating: "b2", count: PosePolicy.keyBytes)).view
    }

    static func run() {
        checkKeys()
        checkPicture()
        checkRefusals()
        checkImpairment()
        checkGrant()
        print("Picture keys, matched views, refusals, slow viewer, stalls, reconnection and revocation passed")
    }

    private static func checkKeys() {
        let pairing = PairingOffer(identifier: UUID(), key: String(repeating: "a1", count: PosePolicy.keyBytes))
        let view = pairing.view
        precondition(PosePolicy.isValidKey(view.key) && view.key != pairing.key && view.key == pairing.view.key)
        precondition(!view.serviceName.contains(view.key) && !view.serviceName.contains(pairing.key))
    }

    private static func checkPicture() {
        let offer = makeOffer()
        let host = ViewHost(offer: offer, generation: 5)
        wait("view listener") { host.port != nil }
        precondition(!host.hasViewer && host.status.phase == .waiting)
        let viewer = Viewer()
        viewer.start(offer.key, port: host.port!, generation: 5)
        wait("viewer admitted") { host.hasViewer }
        let first = draw(160)
        host.show(makeImage(first, revision: 41))
        // No second image follows, so the encoder may not hold this one back.
        wait("first picture") { viewer.last?.header.revision == 41 }
        let received = viewer.last!
        precondition(received.header.isKeyframe && received.header.width == width && received.header.height == height)
        let error = meanError(first, received.pixels)
        precondition(error < 6, "decoded picture differs: \(error)")
        wait("live state") { viewer.state.status == .live }
        precondition(viewer.state.detail == "Session Camera · World revision 41 · 640 × 360")

        // An edited World and a moved subject replace the picture.
        let second = draw(440)
        precondition(meanError(first, second) > 2 * error)
        host.show(makeImage(second, revision: 42))
        wait("edited picture") { viewer.last?.header.revision == 42 }
        let edited = meanError(second, viewer.last!.pixels)
        precondition(edited < 6, "edited picture differs: \(edited)")
        save(second, "host.png")
        save(viewer.last!.pixels, "viewer.png")

        let scenes = (0..<8).map { draw(100 + 50 * $0) }
        for index in 0..<120 {
            host.show(makeImage(scenes[index % 8], revision: 42))
            rest(0.016)
        }
        wait("latency report") { host.status.detail.contains("motion to iPad display p50/p95") }
        print("Loopback, synthetic display:", host.status.detail)
        host.show(makeImage(first, revision: 42, isTracked: false))
        wait("paused shot") { viewer.state.status == .paused }
        wait("stalled state", seconds: 3) { viewer.state.status == .stalled }
        precondition(host.status.phase == .watching && viewer.state.message.contains("Tracking continues"))
        host.show(makeImage(second, revision: 43))
        wait("fresh picture clears the stall") { viewer.state.status == .live }
        viewer.viewfinder.stop()
        wait("viewer left") { !host.hasViewer }
        host.end()
    }

    private static func checkRefusals() {
        let offer = makeOffer()
        let host = ViewHost(offer: offer, generation: 5)
        wait("refusal listener") { host.port != nil }
        let viewer = Viewer()
        viewer.start(offer.key, port: host.port!, generation: 5)
        wait("admitted viewer") { host.hasViewer }
        host.show(makeImage(draw(200), revision: 1))
        wait("admitted picture") { viewer.last != nil }

        // Another device without the key, with the pose key, or with the scanned
        // code but no approved pose session cannot watch or replace the viewer.
        for key in [String(repeating: "0", count: 32), String(repeating: "b2", count: PosePolicy.keyBytes)] {
            let stranger = Viewer()
            stranger.start(key, port: host.port!, generation: 5)
            wait("unpaired viewer reported") { host.status.notice.contains("not paired") }
            precondition(stranger.last == nil && host.hasViewer)
            stranger.viewfinder.stop()
        }
        let onlooker = Viewer()
        onlooker.start(offer.key, port: host.port!, generation: 6)
        wait("session refused") { onlooker.state.message == ViewRefusal.session.trackerRepair }
        precondition(onlooker.last == nil && host.hasViewer)
        onlooker.viewfinder.stop()

        for refusal in [ViewRefusal.version, .format, .size] {
            var hello = ViewHello(generation: 5)
            switch refusal {
            case .version: hello.version = 2
            case .format: hello.formats = ["hevc"]
            default: hello.maximumHeight = 240
            }
            let connection = NWConnection(host: "127.0.0.1", port: NWEndpoint.Port(rawValue: host.port!)!,
                                          using: PosePolicy.parameters(key: offer.key, identity: ViewOffer.identity)!)
            let peer = PoseLink(connection)
            var welcome: ViewWelcome?
            peer.onReady = { [weak peer] in
                peer?.send(hello)
                peer?.receive(ViewWelcome.self) { welcome = $0 }
            }
            peer.start()
            wait("\(refusal) refused") { welcome != nil }
            precondition(welcome?.refusal == refusal.rawValue && welcome?.repair == refusal.trackerRepair)
            wait("\(refusal) reported") { host.status.notice == refusal.hostRepair }
            peer.onReady = {}
            peer.close()
            rest(0.05)
        }
        host.show(makeImage(draw(300), revision: 2))
        wait("admitted viewer unaffected") { viewer.last?.header.revision == 2 }
        viewer.viewfinder.stop()
        host.end()
        precondition(!host.hasViewer)
    }

    private static func checkImpairment() {
        let offer = makeOffer()
        let host = ViewHost(offer: offer, generation: 5)
        wait("relay host") { host.port != nil }
        let relay = Relay(to: host.port!)
        wait("relay listener") { (relay.port ?? 0) != 0 }
        let viewer = Viewer()
        viewer.start(offer.key, port: relay.port!, generation: 5)
        wait("relayed viewer") { host.hasViewer }

        // Keep drawing at the monitor's pace. A healthy pose loop on this thread
        // stands in for tracking: showing a picture may never block it.
        var revision: UInt64 = 100
        var slowest: UInt64 = 0
        let scenes = (0..<8).map { draw(80 + 60 * $0) }
        func animate(_ label: String, seconds: Double = 8, until ready: () -> Bool) {
            let deadline = Date().addingTimeInterval(seconds)
            while !ready() {
                guard Date() < deadline else { print("Timeout: \(label) · \(host.status) · \(viewer.state)"); exit(1) }
                revision += 1
                let image = makeImage(scenes[Int(revision % 8)], revision: revision)
                let start = PosePolicy.now()
                host.show(image)
                slowest = max(slowest, PosePolicy.now() - start)
                rest(0.016)
            }
        }
        animate("relayed picture") { viewer.state.status == .live }

        // Slow consumer: 60 ms each way. Old images are replaced, never queued.
        relay.delay = 0.06
        let before = revision
        animate("slow viewer") { (viewer.last?.header.revision ?? 0) > before + 60 }
        precondition(revision - viewer.last!.header.revision <= 40, "slow viewer queued \(revision - viewer.last!.header.revision)")
        animate("images replaced") { !host.status.detail.contains("replaced before encoding 0") }
        relay.delay = 0
        animate("recovered pace") { viewer.state.status == .live }

        // Loss: nothing arrives. The picture stalls visibly, then catches up.
        relay.isPaused = true
        animate("stalled viewer") { viewer.state.status == .stalled && host.status.phase == .stalled }
        let stalled = revision
        relay.resume()
        animate("current picture after the outage") {
            viewer.state.status == .live && (viewer.last?.header.revision ?? 0) > stalled
        }

        // A decoder that never answers is replaced, and resumes at a keyframe.
        viewer.decoder.set(.stall)
        animate("stuck decoder") { viewer.state.status == .stalled }
        viewer.decoder.set(.none)
        let stuck = revision
        animate("decoder replaced") { viewer.state.status == .live && (viewer.last?.header.revision ?? 0) > stuck }
        viewer.decoder.set(.fail)
        animate("failing decoder") { viewer.state.status == .stalled }
        viewer.decoder.set(.none)
        let failed = revision
        animate("decoder recovered") { viewer.state.status == .live && (viewer.last?.header.revision ?? 0) > failed }

        // Disconnection: the viewer returns by itself and starts at a keyframe.
        relay.cut()
        animate("host noticed") { !host.hasViewer }
        let cut = revision
        animate("viewer reconnected") { viewer.state.status == .live && (viewer.last?.header.revision ?? 0) > cut }

        // A viewer that accepts pictures and never answers is dropped. The
        // working viewfinder can then return.
        viewer.viewfinder.stop()
        animate("viewer stopped") { !host.hasViewer }
        let silent = PoseLink(NWConnection(host: "127.0.0.1", port: NWEndpoint.Port(rawValue: host.port!)!,
                                           using: PosePolicy.parameters(key: offer.key, identity: ViewOffer.identity)!))
        silent.onReady = { [weak silent] in silent?.send(ViewHello(generation: 5)) }
        silent.start()
        animate("silent viewer admitted") { host.hasViewer }
        animate("silent viewer dropped") { !host.hasViewer && host.status.notice.contains("Tracking continues") }
        silent.onReady = {}
        silent.close()
        viewer.start(offer.key, port: relay.port!, generation: 5)
        animate("viewer returned") { host.hasViewer && viewer.state.status == .live }
        // Only the newest image crosses threads, so this stays far below one pose period.
        precondition(slowest < 8_000, "showing a picture blocked for \(slowest) µs")
        viewer.viewfinder.stop()
        host.end()
        relay.stop()
    }

    // The picture follows the pose grant: nothing before approval, its own
    // switch, and no picture after the pose session ends.
    private static func checkGrant() {
        let host = PoseHost(maximumAge: 100_000)
        wait("pose listener") { host.port != nil }
        let key = host.key
        let view = host.offer.view
        let sender = PoseSender()
        sender.sample = { PoseMeasurement(origin: 1, captureUs: PosePolicy.now(), position: .zero, rotation: [0, 0, 0, 1]) }
        sender.pair(address: "127.0.0.1:\(host.port!)", key: key)
        wait("pose approval") { host.phase == .approval }
        precondition(host.view == nil && sender.generation == nil)
        host.approve()
        wait("pose grant") { sender.phase == .approved }
        precondition(host.view != nil && sender.generation == host.generation)
        sender.start(hasPermission: true)
        wait("pose") { host.pose != nil }
        wait("granted view") { host.view?.port != nil }
        host.extract(now: PosePolicy.now())
        precondition(host.extracted.captureUs == host.pose?.measurement.captureUs && host.extracted.ageUs < 100_000)
        let viewer = Viewer()
        viewer.start(view.key, port: host.view!.port!, generation: sender.generation!)
        wait("granted viewer") { host.view!.hasViewer }
        host.view!.show(makeImage(draw(320), revision: 7))
        wait("granted picture") { viewer.last?.header.revision == 7 }
        let granted = host.view!
        host.allowView(false)
        precondition(!granted.hasViewer && granted.status == ViewStatus())
        granted.show(makeImage(draw(100), revision: 8))
        wait("withdrawal explained") { viewer.state.message == ViewRefusal.off.trackerRepair }
        precondition(viewer.last?.header.revision == 7 && host.phase == .sharing && host.pose != nil)
        host.allowView(true)
        wait("picture allowed again") { granted.hasViewer }
        granted.show(makeImage(draw(100), revision: 9))
        wait("picture returned") { viewer.last?.header.revision == 9 && viewer.state.status == .live }
        host.end("Revoked.")
        precondition(host.view == nil && !granted.hasViewer)
        wait("viewer closed") { granted.status.phase == .off }
        host.allowView(true)
        precondition(host.view == nil)
        viewer.viewfinder.stop()
        wait("pose revoked") { sender.phase == .stopped }
        precondition(sender.view == nil && sender.generation == nil)
    }
}
