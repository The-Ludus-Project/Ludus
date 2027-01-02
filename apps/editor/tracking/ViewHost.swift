import Foundation
import Network

/// What the Mac panel shows about the picture. Copied under a lock, so the GUI
/// never waits for the view queue.
struct ViewStatus: Equatable {
    enum Phase { case off, waiting, watching, stalled }
    var phase = Phase.off
    /// A refusal or failure with its repair. Shown without opening Details.
    var notice = ""
    var detail = ""

    var label: String {
        switch phase {
        case .off: return "Show on iPad"
        case .waiting: return "Show on iPad · Waiting"
        case .watching: return "Show on iPad · Live"
        case .stalled: return "Show on iPad · Stalled"
        }
    }
}

/// Sends the drawn Session Camera to the one iPad that holds the view key. It
/// owns its queue, connection and encoder. The drawing thread only replaces
/// the newest image, and the pose link never waits for any of this.
final class ViewHost {
    private let queue = DispatchQueue(label: "org.ludus.view-host", qos: .userInitiated)
    private let mailbox = ViewMailbox<ViewImage>()
    private let encoder = ViewEncoder()
    private let camera: String
    private let generation: UInt64
    private let statusLock = NSLock()
    private var published = ViewStatus(phase: .waiting)
    private var announcedPort: UInt16?
    private var isAllowed: Bool

    private var listener: NWListener?
    private var candidate: PoseLink?
    private var viewer: PoseLink?
    private var pacer = ViewPacer()
    private var trace = ViewTrace()
    private var notice = ""
    private var picture = ""
    private var hasEnded = false
    private static let encoderNotice = "This Mac could not encode the picture. Tracking continues."

    init(offer: ViewOffer, generation: UInt64, camera: String = PosePolicy.camera, isAllowed: Bool = true) {
        self.camera = camera
        self.isAllowed = isAllowed
        self.generation = generation
        queue.async { [self] in
            listen(offer)
            checkTimer()
        }
    }

    var status: ViewStatus { withStatusLock { isAllowed ? published : ViewStatus() } }
    var port: UInt16? { withStatusLock { announcedPort } }
    var hasViewer: Bool { mailbox.canAccept }

    private func withStatusLock<T>(_ body: () -> T) -> T {
        statusLock.lock()
        defer { statusLock.unlock() }
        return body()
    }

    /// Any thread. Returns at once and replaces an image that has not been encoded.
    func show(_ image: ViewImage) {
        guard image.isValid, mailbox.put(image) else { return }
        queue.async { [weak self] in
            guard let self else { return }
            self.mailbox.beginDelivery()
            self.encodeNewest()
        }
    }

    /// Any thread. Withdraws the picture before returning. The listener stays, so
    /// the iPad learns why the picture stopped and when it is back.
    func allow(_ isAllowed: Bool) {
        withStatusLock { self.isAllowed = isAllowed }
        if !isAllowed { mailbox.close() }
        queue.async { [self] in
            notice = ""
            if !withStatusLock({ self.isAllowed }) { viewer?.close() }
            publish()
        }
    }

    /// Any thread. Stops accepting images before returning.
    func end() {
        mailbox.close()
        queue.async { [self] in
            hasEnded = true
            listener?.cancel()
            listener = nil
            let peers = [candidate, viewer]
            candidate = nil
            viewer = nil
            for peer in peers { peer?.close() }
            mailbox.close()
            encoder.reset()
            publish()
        }
    }

    private func listen(_ offer: ViewOffer) {
        guard !hasEnded, let parameters = PosePolicy.parameters(key: offer.key, identity: ViewOffer.identity),
              let listener = try? NWListener(using: parameters) else {
            notice = "Cannot offer the picture. Check Local Network access."
            return
        }
        self.listener = listener
        listener.service = NWListener.Service(name: offer.serviceName, type: ViewOffer.serviceType, domain: "local.")
        listener.stateUpdateHandler = { [weak self, weak listener] state in
            guard let self, let listener, self.listener === listener else { return }
            switch state {
            case .ready:
                self.withStatusLock { self.announcedPort = listener.port?.rawValue }
            case .failed, .waiting:
                self.notice = "Cannot offer the picture. Check Local Network access, then turn Show on iPad off and on."
                listener.cancel()
                self.listener = nil
                self.publish()
            default: break
            }
        }
        listener.newConnectionHandler = { [weak self] connection in
            // One connection at a time may authenticate. A peer without the key
            // never reaches, replaces or delays the admitted viewer.
            guard let self, !self.hasEnded, self.candidate == nil else { connection.forceCancel(); return }
            self.examine(connection)
        }
        listener.start(queue: queue)
    }

    private func examine(_ connection: NWConnection) {
        let peer = PoseLink(connection)
        candidate = peer
        var isAuthenticated = false
        peer.onEnd = { [weak self, weak peer] in
            guard let self, let peer, self.candidate === peer else { return }
            self.candidate = nil
            guard !isAuthenticated else { return }
            self.notice = "Refused a device that is not paired. Only the paired iPad can watch."
            self.publish()
        }
        peer.onReady = { [weak self, weak peer] in
            isAuthenticated = true
            peer?.receive(ViewHello.self) { [weak self, weak peer] hello in
                guard let self, let peer, self.candidate === peer else { return }
                self.answer(hello, peer)
            }
        }
        peer.start(on: queue)
        queue.asyncAfter(deadline: .now() + .seconds(ViewPolicy.helloSeconds)) { [weak self, weak peer] in
            guard let self, let peer, self.candidate === peer else { return }
            peer.close()
        }
    }

    private func answer(_ hello: ViewHello, _ peer: PoseLink) {
        let refusal = hello.refusal(for: generation) ?? (withStatusLock { isAllowed } ? nil : .off)
        peer.send(ViewWelcome(camera: camera, refusal: refusal?.rawValue))
        if let refusal {
            // The viewer closes after reading the reason. The hello deadline
            // closes a peer that does not.
            notice = refusal.hostRepair
            publish()
            return
        }
        candidate = nil
        let previous = viewer
        viewer = peer
        previous?.close()
        peer.onEnd = { [weak self, weak peer] in
            guard let self, let peer, self.viewer === peer else { return }
            self.viewer = nil
            self.mailbox.close()
            self.publish()
        }
        pacer = ViewPacer()
        trace = ViewTrace()
        notice = ""
        mailbox.open()
        receive(from: peer)
        publish()
    }

    private func receive(from peer: PoseLink) {
        peer.receive(ViewReceipt.self) { [weak self, weak peer] receipt in
            guard let self, let peer, self.viewer === peer else { return }
            guard self.pacer.acknowledge(receipt), receipt.shown.map({ self.trace.show($0) }) ?? true else {
                self.notice = "The iPad sent an invalid picture report. Reconnecting."
                peer.close()
                return
            }
            self.encodeNewest()
            self.receive(from: peer)
        }
    }

    private func encodeNewest() {
        let start = PosePolicy.now()
        guard let peer = viewer, !mailbox.isEmpty, let slot = pacer.begin(now: start) else { return }
        guard let image = mailbox.take() else { pacer.abandon(slot.sequence); return }
        encoder.encode(image, sequence: slot.sequence, isKeyframe: slot.isKeyframe) { [weak self, weak peer] encoded in
            guard let self else { return }
            let end = PosePolicy.now()
            self.queue.async { [weak peer] in
                guard let peer, self.viewer === peer else { return }
                self.send(encoded, image, slot, startUs: start, endUs: end, to: peer)
            }
        }
    }

    private func send(_ encoded: ViewPicture?, _ image: ViewImage, _ slot: ViewPacer.Slot,
                      startUs: UInt64, endUs: UInt64, to peer: PoseLink) {
        guard let encoded, let payload = encoded.encode() else {
            pacer.abandon(slot.sequence)
            notice = Self.encoderNotice
            publish()
            return
        }
        var header = ViewHeader()
        header.isKeyframe = !encoded.parameterSets.isEmpty
        header.payloadBytes = UInt32(payload.count)
        header.generation = generation
        header.sequence = slot.sequence
        header.revision = image.revision
        header.captureUs = image.source.captureUs
        header.ageUs = UInt32(clamping: image.source.ageUs)
        header.renderUs = image.source.captureUs == 0 ? 0 : ViewHeader.duration(from: image.source.extractedUs, to: image.drawnUs)
        header.queueUs = ViewHeader.duration(from: image.drawnUs, to: startUs)
        header.encodeUs = ViewHeader.duration(from: startUs, to: endUs)
        header.width = UInt16(image.width)
        header.height = UInt16(image.height)
        trace.send(header)
        picture = "World revision \(image.revision) · \(image.width) × \(image.height) H.264"
        if notice == Self.encoderNotice { notice = "" }
        var record = header.data
        record.append(payload)
        peer.sendBytes(record)
    }

    private func checkTimer() {
        queue.asyncAfter(deadline: .now() + .milliseconds(ViewPolicy.serviceMilliseconds)) { [weak self] in
            guard let self, !self.hasEnded else { return }
            if self.pacer.hasExpired(now: PosePolicy.now()), let peer = self.viewer {
                self.notice = "The iPad stopped responding. Waiting for it to reconnect. Tracking continues."
                peer.close()
            }
            self.publish()
            self.checkTimer()
        }
    }

    private func publish() {
        var next = ViewStatus()
        if !hasEnded {
            next.phase = viewer == nil ? .waiting : pacer.isStalled(now: PosePolicy.now()) ? .stalled : .watching
            var parts: [String] = []
            if viewer != nil {
                parts.append(picture)
                if let interface = viewer?.connection.currentPath?.availableInterfaces.first {
                    parts.append("\(interface.type) \(interface.name)")
                }
                parts.append(trace.summary)
                parts.append("in flight \(pacer.inFlight)/\(ViewPolicy.window)")
                parts.append("replaced before encoding \(mailbox.dropped)")
            }
            next.notice = notice
            next.detail = parts.filter { !$0.isEmpty }.joined(separator: " · ")
        }
        withStatusLock { published = next }
    }
}
