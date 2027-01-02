import CoreImage
import Foundation
import Network
import simd
@testable import LudusPoseHost

@main
struct PoseTests {
    static func wait(_ label: String, until ready: () -> Bool) {
        let deadline = Date().addingTimeInterval(5)
        while !ready() {
            if Date() >= deadline {
                print("Timeout: \(label)")
                exit(1)
            }
            RunLoop.main.run(until: Date().addingTimeInterval(0.005))
        }
    }

    static func decode(_ imageData: Data) -> PairingOffer? {
        guard let image = CIImage(data: imageData),
              let detector = CIDetector(ofType: CIDetectorTypeQRCode, context: nil,
                                         options: [CIDetectorAccuracy: CIDetectorAccuracyHigh]),
              let feature = detector.features(in: image).first as? CIQRCodeFeature,
              let text = feature.messageString else { return nil }
        return PairingOffer(text)
    }

    static func checkOffers() {
        let key = String(repeating: "a1", count: PosePolicy.keyBytes)
        let offer = PairingOffer(identifier: UUID(), key: key)
        guard let png = offer.makeQRCode(), let image = CIImage(data: png),
              let rendered = CIContext().pngRepresentation(
                  of: image.transformed(by: CGAffineTransform(scaleX: 5, y: 5)),
                  format: .RGBA8, colorSpace: CGColorSpaceCreateDeviceRGB()),
              let scanned = decode(rendered) else { fatalError("Cannot read Mac code") }
        precondition(scanned.text == offer.text && scanned.endpoint == offer.endpoint)
        precondition(PairingOffer(" " + offer.text + "\n")?.text == offer.text)
        for invalid in ["", "https://example.org", offer.text + "|extra", String(offer.text.dropLast()),
                        offer.text.replacingOccurrences(of: "v1", with: "v2"),
                        offer.text.replacingOccurrences(of: offer.identifier.uuidString, with: "localhost"),
                        offer.text.replacingOccurrences(of: key, with: String(repeating: "z", count: key.count))] {
            precondition(PairingOffer(invalid) == nil)
        }
    }

    // Drive the actual Editor listener through the same sender as the iPad.
    // Read the one-use key from a private pipe, never a command line or log.
    static func simulateTracker() {
        guard let encoded = readLine(), let data = Data(base64Encoded: encoded),
              let offer = decode(data) else { exit(1) }
        let sender = PoseSender(frameDriven: true)
        var latest: PoseMeasurement?
        sender.sample = { latest }
        sender.pair(offer)
        let view = offer.view
        let viewfinder = ViewLinkChecks.makeEvidenceViewer()
        wait("Editor approval") { sender.phase == .approved }
        // Let the Editor assert the wait-for-local-Start step before granting.
        guard let command = readLine(), command == "start" || command == "start-still" else { exit(1) }
        sender.start(hasPermission: true)
        viewfinder.start(view, generation: sender.generation!)
        // Model a 60 Hz sensor with 30 ms of fixed capture-to-callback
        // latency. Keep capture timestamps independent of host requests.
        let start = PosePolicy.now()
        var next: UInt64 = 0
        while sender.phase == .sharing {
            let now = PosePolicy.now()
            let frame = (now - start) * 60 / PosePolicy.microseconds
            if frame >= next {
                let seconds = Double(frame) / 60
                // A replacement grant starts still at a different physical position.
                let x = command == "start-still" ? 7 : Float(sin(seconds * .pi / 2))
                let capture = start + frame * PosePolicy.microseconds / 60 - 30_000
                latest = PoseMeasurement(origin: 1, captureUs: capture, position: [x, 0, 0], rotation: [0, 0, 0, 1])
                sender.frameReady()
                next = frame + 1
            }
            RunLoop.main.run(until: Date().addingTimeInterval(0.001))
        }
    }

    static func checkFrameTiming() {
        let request = PoseRequest(generation: 1, sequence: 1, sentUs: 200_000, waitForFrame: true)
        let sample = PoseMeasurement(origin: 1, captureUs: 70_000, position: .zero, rotation: [0, 0, 0, 1])
        func accept(_ waited: UInt64?, roundTrip: UInt64 = 18_000) -> PoseAdmission.Result {
            var gate = PoseAdmission()
            let reply = PoseReply(request: request, deviceUs: 100_000, measurement: sample, waitedUs: waited)
            return gate.admit(reply, for: request, now: request.sentUs + roundTrip, maxAge: 100_000)
        }
        guard case .accepted(let pose) = accept(16_000), pose.captureUs == 187_000,
              pose.uncertaintyUs == 1_000 else { fatalError("frame wait included as network time") }
        for invalid: UInt64? in [nil, 18_001, UInt64.max] {
            guard case .rejected = accept(invalid) else { fatalError("invalid frame wait") }
        }
        guard case .rejected = accept(25_001, roundTrip: 26_000) else { fatalError("excess frame wait") }
        guard case .lost = accept(20_000, roundTrip: 51_000) else { fatalError("full exchange too long") }
    }

    static func checkFrameStop() {
        let sender = PoseSender(frameDriven: true)
        var reads = 0
        var wakes = 0
        sender.sample = {
            reads += 1
            return PoseMeasurement(origin: 1, captureUs: PosePolicy.now(), position: .zero, rotation: [0, 0, 0, 1])
        }
        let host = PoseHost(maximumAge: 100_000)
        wait("frame listener") { host.port != nil }
        sender.pair(address: "127.0.0.1:\(host.port!)", key: host.key)
        wait("frame approval") { host.phase == .approval }
        host.approve()
        wait("frame grant") { sender.phase == .approved }
        host.wakeConsumer = { wakes += 1 }
        sender.start(hasPermission: true)
        wait("pending frame") { sender.isAwaitingFrame }
        let before = reads
        sender.frameReady()
        sender.frameReady()
        precondition(reads == before + 1)
        wait("consumer notified") { wakes == 1 }
        let first = host.pose?.sequence
        wait("timeout without camera") { host.pose?.sequence != first }
        precondition(wakes == 1)
        wait("Stop before callback") { sender.isAwaitingFrame }
        sender.stop()
        let stopped = reads
        sender.frameReady()
        wait("frame connection closed") { host.phase == .ended }
        RunLoop.main.run(until: Date().addingTimeInterval(0.05))
        precondition(reads == stopped && !sender.isAwaitingFrame && host.pose == nil)
    }

    static func checkGuide() {
        var guide = MotionGuide()
        var pose = PoseMeasurement(origin: 1, captureUs: 1, position: .zero, rotation: [0, 0, 0, 1])
        func update(_ position: SIMD3<Float>) {
            pose.captureUs += 20_000
            pose.position = position
            guide.receive(pose)
            guide.extract(pose)
            guide.publish()
        }
        func rest(_ x: Float) {
            for _ in 0...100 { update([x, 0, 0]) }
        }
        precondition(guide.prompt.isEmpty)
        guide.beginMovement()
        update(.zero)
        update([0.01, 0, 0])
        precondition(guide.step == .move(0))
        // Unrendered poses can cross the threshold, then return before
        // the camera is extracted. A hold also invalidates an in-flight frame.
        pose.captureUs += 20_000
        pose.position = [0.1, 0, 0]
        guide.receive(pose)
        precondition(guide.step == .move(0))
        guide.extract(pose)
        precondition(guide.step == .move(0))
        guide.hold(trackingUnavailable: false)
        guide.publish()
        precondition(guide.step == .move(0))
        pose.position = .zero
        guide.resume(pose)
        update([0.1, 0, 0])
        precondition(guide.step == .move(1))
        update([0.1, 0.1, 0])
        update([0.1, 0.1, -0.1])
        precondition(guide.step == .move(3))
        let axes: [SIMD3<Float>] = [[0, 1, 0], [1, 0, 0], [0, 0, 1]]
        for axis in axes {
            let turn = simd_quatf(angle: 0.3, axis: axis)
            pose.rotation = (turn * simd_quatf(vector: pose.rotation)).vector
            update(pose.position)
        }
        precondition(guide.step == .cover)
        guide.hold(trackingUnavailable: false)
        guide.resume(pose)
        precondition(guide.step == .cover)
        guide.hold(trackingUnavailable: false)
        guide.hold(trackingUnavailable: true)
        guide.resume(pose)
        precondition(guide.step == .reset)
        guide.hold(trackingUnavailable: false)
        guide.resume(pose)
        precondition(guide.step == .reset)
        guide.hold(trackingUnavailable: false)
        pose.origin += 1
        guide.resume(pose)
        precondition(guide.step == .finished)

        pose.rotation = [0, 0, 0, 1]
        pose.position = .zero
        guide.beginTravel()
        precondition(guide.step == .setup)
        guide.setMark(pose)
        rest(-0.50)
        precondition(guide.step == .outward)
        update([0.5, 0, 0])
        for _ in 0...110 { guide.receive(pose) }
        precondition(guide.step == .outward && guide.prompt.contains("Stay still"))
        guide.hold(trackingUnavailable: false)
        guide.resume(pose)
        precondition(guide.step == .interrupted)
        for travel: Float in [0.5, 0.55] {
            guide.beginTravel()
            pose.position = .zero
            guide.setMark(pose)
            for _ in 0..<10 {
                precondition(guide.step == .outward)
                rest(travel)
                precondition(guide.step == .returning)
                rest(0.01)
            }
            precondition(guide.step == .results)
            precondition(guide.prompt.contains(travel == 0.5 ? "Within targets" : "Outside targets"))
        }
    }

    static func main() {
        if CommandLine.arguments.dropFirst() == ["--simulate-tracker"] {
            simulateTracker()
            return
        }
        ViewChecks.run()
        ViewLinkChecks.run()
        checkOffers()
        checkGuide()
        checkFrameTiming()
        checkFrameStop()
        let age: UInt64 = 100_000
        var gate = PoseAdmission()
        let sample = PoseMeasurement(origin: 2, captureUs: 90_000, position: .zero, rotation: [0, 0, 0, 1])
        var request = PoseRequest(generation: 1, sequence: 1, sentUs: 200_000)
        var reply = PoseReply(request: request, deviceUs: 100_000, measurement: sample)
        func evaluate() -> PoseAdmission.Result {
            gate.admit(reply, for: request, now: 220_000, maxAge: age)
        }
        guard case .accepted(let timed) = evaluate(), timed.captureUs == 200_000,
              timed.uncertaintyUs == 10_000 else { fatalError("clock mapping") }
        guard case .rejected = evaluate() else { fatalError("duplicate") }
        request.sequence += 1
        guard case .rejected = evaluate() else { fatalError("wrong echo") }
        reply.request = request
        reply.measurement?.origin = 1
        guard case .rejected = evaluate() else { fatalError("old origin") }
        for invalid in [SIMD4<Float>.zero, [.nan, 0, 0, 1]] {
            request.sequence += 1
            reply.request = request
            reply.measurement = sample
            reply.measurement?.rotation = invalid
            guard case .rejected = evaluate() else { fatalError("invalid rotation") }
        }
        request.sequence += 1
        reply.request = request
        reply.measurement = sample
        reply.deviceUs += age
        guard case .lost = evaluate() else { fatalError("expired pose") }

        let sender = PoseSender()
        var samples = 0
        var positionX: Float = 0
        sender.sample = {
            samples += 1
            var current = sample
            current.captureUs = PosePolicy.now()
            current.position.x = positionX
            return current
        }
        func pair(_ host: PoseHost, wrongKey: Bool = false) -> (String, String) {
            wait("listener") { host.port != nil }
            let address = "127.0.0.1:\(host.port!)"
            let key = wrongKey ? String(repeating: "0", count: 32) : host.key
            sender.pair(address: address, key: key)
            wait("TLS") { host.phase == .approval || host.phase == .ended }
            return (address, key)
        }
        let expired = PoseHost(maximumAge: age)
        precondition(expired.secondsRemaining <= PosePolicy.pairingSeconds)
        precondition(expired.secondsRemaining > 0)
        precondition(!expired.offer.serviceName.contains(expired.key))
        precondition(!expired.checkDeadline(at: .now + .seconds(PosePolicy.pairingSeconds + 1)))
        expired.approve()
        precondition(expired.phase == .ended && PairingOffer(expired.offer.text) == nil)
        let wrong = PoseHost(maximumAge: age)
        _ = pair(wrong, wrongKey: true)
        precondition(wrong.phase == .ended)
        let denied = PoseHost(maximumAge: age)
        _ = pair(denied)
        denied.approve()
        wait("permission") { sender.phase == .approved }
        sender.start(hasPermission: false)
        precondition(sender.phase == .stopped && samples == 0)
        wait("permission refusal") { denied.phase == .ended }

        // Authenticated but malformed records must not reach the camera.
        for bytes in [Data([0, 0]), Data([255, 255]), Data([1, 0, 123])] {
            let malformed = PoseHost(maximumAge: age)
            wait("malformed listener") { malformed.port != nil }
            let connection = NWConnection(host: "127.0.0.1", port: NWEndpoint.Port(rawValue: malformed.port!)!,
                                          using: PosePolicy.parameters(key: malformed.key)!)
            let peer = PoseLink(connection)
            peer.onReady = {
                peer.receive(PoseRequest.self) { _ in
                    connection.send(content: bytes, completion: .idempotent)
                }
            }
            peer.start()
            wait("malformed peer approval") { malformed.phase == .approval }
            malformed.approve()
            wait("malformed record rejected") { malformed.phase == .ended }
            precondition(malformed.pose == nil)
            peer.onReady = {}
            peer.close()
        }

        let host = PoseHost(maximumAge: age)
        let (address, key) = pair(host)
        precondition(host.pose == nil && samples == 0 && host.phase == .approval)
        precondition(host.key.isEmpty && host.message.contains(host.offer.recipient))
        host.approve()
        wait("grant") { sender.phase == .approved }
        precondition(samples == 0)
        sender.start(hasPermission: true)
        wait("first pose") { host.pose != nil }
        precondition(host.readPose()?.measurement.position.x == 0)
        positionX = 0.5
        wait("next reply before calibration confirmation") { host.pose?.measurement.position.x == positionX }
        host.calibrate()
        host.measure(now: PosePolicy.now())
        precondition(host.statistics.contains("0.500 m") && host.statistics.contains("age p50/p95"))
        host.expireSample(now: PosePolicy.now() + age + 1)
        precondition(host.pose == nil && host.message.contains("fresh pose"))
        wait("fresh pose after delay") { host.pose != nil }
        let other = PoseSender()
        other.pair(address: address, key: key)
        wait("second writer refused") { other.phase == .stopped }
        precondition(host.phase == .sharing)
        sender.stop()
        let stopped = samples
        wait("local stop") { host.phase == .ended }
        precondition(host.message.contains("Tracker disconnected") && !host.message.contains("rejected"))
        sender.start(hasPermission: true)
        host.approve()
        precondition(sender.phase == .stopped && host.pose == nil && samples == stopped)

        let unavailable = PoseHost(maximumAge: age)
        _ = pair(unavailable)
        unavailable.approve()
        wait("approved before network loss") { sender.phase == .approved }
        sender.start(hasPermission: true)
        wait("sharing before network loss") { unavailable.pose != nil }
        // Sever the host and stop before the network callback can reach the sender.
        unavailable.end("Network lost")
        sender.stop()
        let beforeRestore = samples
        precondition(sender.phase == .stopped)
        let replacement = PoseHost(maximumAge: age)
        _ = pair(replacement)
        replacement.approve()
        wait("replacement approved") { sender.phase == .approved }
        precondition(samples == beforeRestore && replacement.pose == nil)
        sender.start(hasPermission: true)
        wait("replacement pose") { replacement.pose != nil }
        replacement.end("Revoked")
        wait("revocation") { sender.phase == .stopped }
        precondition(replacement.pose == nil)
        print("Pose admission, TLS pairing, permission, single writer, stop, re-pair and revocation passed")
    }
}
