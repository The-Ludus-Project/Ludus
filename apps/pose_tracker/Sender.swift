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
    var changed: () -> Void = {}
    var sample: () -> PoseMeasurement? = { nil }
    private var link: PoseLink?
    private var grant: PoseRequest?
    private var lastPoll: UInt64 = 0

    func pair(address: String, key: String) {
        stop()
        let parts = address.split(separator: ":", omittingEmptySubsequences: false)
        guard parts.count == 2, let ip = IPv4Address(String(parts[0])),
              let port = NWEndpoint.Port(String(parts[1])), port.rawValue != 0,
              let parameters = PosePolicy.parameters(key: key) else {
            stop("Check the Mac address, port and 32-digit key.")
            return
        }
        let connection = NWConnection(host: .ipv4(ip), port: port, using: parameters)
        let peer = PoseLink(connection)
        link = peer
        phase = .pairing
        recipient = "Mac \(address) · \(PosePolicy.camera)"
        message = "Waiting for approval on the Mac"
        changed()
        peer.onEnd = { [weak self, weak peer] in
            guard let self, self.link === peer else { return }
            self.stop("Connection ended. Check Local Network access and pair again.")
        }
        peer.onReady = { [weak self] in self?.receive() }
        peer.start()
        DispatchQueue.main.asyncAfter(deadline: .now() + .seconds(Int(PosePolicy.pairingSeconds))) { [weak self, weak peer] in
            guard let self, let peer, self.link === peer, self.phase != .sharing else { return }
            self.stop("Pairing expired. Request a new key on the Mac.")
        }
    }

    func start(hasPermission: Bool) {
        guard hasPermission else { stop("Allow Camera in Settings, then pair again."); return }
        guard phase == .approved, let grant, let link else { return }
        phase = .sharing
        message = "Sharing pose"
        changed()
        lastPoll = PosePolicy.now()
        link.send(PoseReply(request: grant, deviceUs: lastPoll))
        receive()
        checkHeartbeat()
    }

    func stop(_ reason: String = "") {
        let previous = link
        link = nil
        grant = nil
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

    private func receive() {
        link?.receive(PoseRequest.self) { [weak self, weak link] request in
            guard let self, let link, self.link === link else { return }
            guard request.version == PosePolicy.version, request.camera == PosePolicy.camera,
                  request.generation > 0 else { link.close(); return }
            if self.phase == .pairing, request.sequence == 0 {
                self.grant = request
                self.phase = .approved
                self.message = "Ready · No motion sent"
                self.changed()
                return
            }
            guard self.phase == .sharing, let previous = self.grant,
                  request.generation == previous.generation, request.sequence > previous.sequence
            else { link.close(); return }
            self.grant = request
            let measurement = self.sample()
            self.lastPoll = PosePolicy.now()
            link.send(PoseReply(request: request, deviceUs: self.lastPoll, measurement: measurement))
            self.receive()
        }
    }
}
