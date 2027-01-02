import Foundation
import Network
#if LUDUS_POSE_LINK_TESTS
@testable import LudusPoseHost
#endif

// No background queue of frames. Only a new local Start can arm the current
// authenticated connection. Camera permission and host approval alone cannot.
final class PoseSender {
    enum Phase: Equatable {
        case stopped, pairing, approved, sharing
    }

    private(set) var phase = Phase.stopped
    private(set) var recipient = ""
    private(set) var message = "Sharing stopped"
    private(set) var hasConnected = false
    // Where the paired Mac offers its picture. Cleared with the pose grant.
    private(set) var view: ViewOffer?
    var generation: UInt64? { grant?.generation }
    var changed: () -> Void = {}
    var sample: () -> PoseMeasurement? = { nil }
    private var link: PoseLink?
    private var grant: PoseRequest?
    private var lastPoll: UInt64 = 0
    private let frameDriven: Bool
    private(set) var isAwaitingFrame = false

    init(frameDriven: Bool = false) {
        self.frameDriven = frameDriven
    }

    func pair(_ offer: PairingOffer) {
        connect(to: offer.endpoint, key: offer.key, recipient: offer.recipient)
        if phase == .pairing { view = offer.view }
    }

    #if LUDUS_POSE_LINK_TESTS
    func pair(address: String, key: String) {
        let parts = address.split(separator: ":")
        guard parts.count == 2, let ip = IPv4Address(String(parts[0])),
              let port = NWEndpoint.Port(String(parts[1])) else { return }
        connect(to: .hostPort(host: .ipv4(ip), port: port), key: key, recipient: "Test Mac")
    }
    #endif

    private func connect(to endpoint: NWEndpoint, key: String, recipient: String) {
        stop()
        guard let parameters = PosePolicy.parameters(key: key) else {
            stop("Invalid code. Scan a fresh code on the Mac.")
            return
        }
        let connection = NWConnection(to: endpoint, using: parameters)
        let peer = PoseLink(connection)
        link = peer
        phase = .pairing
        self.recipient = "\(recipient) · \(PosePolicy.camera)"
        message = "Connecting to nearby Mac…"
        changed()
        peer.onEnd = { [weak self, weak peer] in
            guard let self, let peer, self.link === peer else { return }
            if self.hasConnected {
                self.stop("Mac disconnected or revoked access. Choose Pair iPad on the Mac and scan again.")
            } else if peer.connection.currentPath?.unsatisfiedReason == .localNetworkDenied {
                self.stop("Allow Local Network for Ludus Tracker in Settings, then scan again.")
            } else if case .tls = peer.failure {
                self.stop("The Mac rejected this code. Choose Pair iPad on the Mac for a fresh code.")
            } else if case .posix(.ECONNREFUSED) = peer.failure {
                self.stop("The Mac is no longer listening. Choose Pair iPad on the Mac and scan again.")
            } else {
                self.stop("Cannot reach the Mac. Check Wi-Fi and Local Network access, then scan a fresh code.")
            }
        }
        peer.onReady = { [weak self, weak peer] in
            guard let self, let peer, self.link === peer else { return }
            self.hasConnected = true
            self.message = "Approve on the Mac"
            self.changed()
            self.receive()
        }
        peer.start()
        DispatchQueue.main.asyncAfter(deadline: .now() + .seconds(12)) { [weak self, weak peer] in
            guard let self, let peer, self.link === peer, !self.hasConnected else { return }
            self.stop("Mac did not respond. Turn on Wi-Fi and Bluetooth, check Local Network access and rescan.")
        }
        DispatchQueue.main.asyncAfter(deadline: .now() + .seconds(Int(PosePolicy.pairingSeconds))) { [weak self, weak peer] in
            guard let self, let peer, self.link === peer, self.phase != .sharing else { return }
            self.stop("Pairing expired. Choose Pair iPad on the Mac and scan again.")
        }
    }

    func start(hasPermission: Bool) {
        guard hasPermission else { stop("Allow Camera in Settings, then pair again."); return }
        guard phase == .approved, let grant, let link else { return }
        phase = .sharing
        message = "Sharing pose"
        changed()
        lastPoll = PosePolicy.now()
        link.send(PoseReply(request: grant, deviceUs: lastPoll, waitedUs: frameDriven ? 0 : nil))
        receive()
        checkHeartbeat()
    }

    func stop(_ reason: String = "") {
        let previous = link
        link = nil
        grant = nil
        view = nil
        isAwaitingFrame = false
        hasConnected = false
        phase = .stopped
        recipient = ""
        message = reason.isEmpty ? "Sharing stopped" : "Sharing stopped. " + reason
        previous?.close()
        changed()
    }

    private func checkHeartbeat() {
        DispatchQueue.main.asyncAfter(deadline: .now() + 1) { [weak self, weak link] in
            guard let self, let link, self.link === link else { return }
            if PosePolicy.now() - self.lastPoll >= PosePolicy.idleSeconds * PosePolicy.microseconds {
                self.stop("Mac unreachable. Pair again.")
            } else {
                self.checkHeartbeat()
            }
        }
    }

    // One request can wait for one camera callback. No ARFrame, measurement
    // or queued send survives cancellation. A stalled camera still reports loss.
    func frameReady() {
        guard isAwaitingFrame, phase == .sharing, let grant, let link else { return }
        isAwaitingFrame = false
        let measurement = sample()
        let now = PosePolicy.now()
        let waited = min(now - lastPoll, PosePolicy.frameWaitUs)
        link.send(PoseReply(request: grant, deviceUs: now, measurement: measurement, waitedUs: waited))
        receive()
    }

    private func receive() {
        link?.receive(PoseRequest.self) { [weak self, weak link] request in
            guard let self, let link, self.link === link else { return }
            guard request.version == PosePolicy.version, request.camera == PosePolicy.camera,
                  request.generation > 0 else { link.close(); return }
            if self.phase == .pairing, request.sequence == 0 {
                self.grant = request
                self.phase = .approved
                self.message = "Ready to share"
                self.changed()
                return
            }
            guard self.phase == .sharing, let previous = self.grant,
                  request.generation == previous.generation, request.sequence > previous.sequence
            else { link.close(); return }
            self.grant = request
            self.lastPoll = PosePolicy.now()
            if self.frameDriven && request.waitForFrame == true {
                self.isAwaitingFrame = true
                let deadline = DispatchTime.now() + .microseconds(Int(PosePolicy.frameWaitUs))
                DispatchQueue.main.asyncAfter(deadline: deadline) { [weak self, weak link] in
                    guard let self, let link, self.link === link, self.grant == request else { return }
                    self.frameReady()
                }
            } else {
                let measurement = self.sample()
                link.send(PoseReply(request: request, deviceUs: PosePolicy.now(), measurement: measurement))
                self.receive()
            }
        }
    }
}
