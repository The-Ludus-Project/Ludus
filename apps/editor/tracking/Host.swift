import Foundation
import Network
import simd

struct TimedPose {
    let measurement: PoseMeasurement
    let sequence: UInt64
    let captureUs: UInt64
    let uncertaintyUs: UInt64
}

// Device send falls between request + time deliberately spent waiting for
// a frame and receipt. Keep the full round trip for the hard admission limits.
struct PoseAdmission {
    enum Result {
        case accepted(TimedPose), repeated, lost, rejected
    }

    private var origin: UInt64 = 0
    private var captureUs: UInt64 = 0
    private var mappedUs: UInt64 = 0
    private var sequence: UInt64 = 0

    mutating func admit(_ reply: PoseReply, for request: PoseRequest, now: UInt64, maxAge: UInt64) -> Result {
        guard reply.request == request, request.sequence > sequence, now >= request.sentUs else { return .rejected }
        sequence = request.sequence
        guard let sample = reply.measurement else { return .lost }
        guard sample.isValid, sample.origin >= origin, sample.captureUs <= reply.deviceUs,
              sample.captureUs >= captureUs else { return .rejected }
        let roundTrip = now - request.sentUs
        let waited = reply.waitedUs ?? 0
        guard (request.waitForFrame == true) == (reply.waitedUs != nil),
              waited <= PosePolicy.frameWaitUs, waited <= roundTrip, waited <= reply.deviceUs else { return .rejected }
        let localAge = reply.deviceUs - sample.captureUs
        guard roundTrip <= 2 * PosePolicy.maximumUncertaintyUs, roundTrip <= maxAge,
              localAge <= maxAge - roundTrip, localAge <= request.sentUs else { return .lost }
        if sample.captureUs == captureUs { return .repeated }
        let transit = roundTrip - waited
        let time = request.sentUs + waited + transit / 2 - localAge
        guard time > mappedUs else { return .rejected }
        origin = sample.origin
        captureUs = sample.captureUs
        mappedUs = time
        return .accepted(TimedPose(measurement: sample, sequence: sequence,
                                   captureUs: time, uncertaintyUs: (transit + 1) / 2))
    }
}

final class PoseHost {
    enum Phase { case listening, approval, waiting, sharing, ended }
    private(set) var phase = Phase.listening
    private var status = "Preparing pairing…"
    private enum HoldReason { case late, trackingUnavailable, originChanged, disconnected }
    private var lastHold: HoldReason?
    var message: String {
        if phase == .sharing && pose == nil {
            if lastHold == .late { return "Shot paused · Waiting for a fresh pose. Keep the iPad close to the Mac." }
            return holds == 0 && mark == nil
                ? "Finding the room · Point the rear camera at a well-lit surface and move slowly."
                : "Shot paused · Uncover the rear camera. Move slowly until tracking returns, or tap Reset tracking on iPad."
        }
        return status
    }
    // A single notification credit. The consumer re-arms it on the UI
    // thread. While busy, newer poses replace the snapshot without a queue.
    var wakeConsumer: (() -> Void)?
    private(set) var pose: TimedPose?
    private(set) var holds: UInt64 = 0
    private(set) var discarded: UInt64 = 0
    private(set) var key = ""
    private let identifier = UUID()
    var offer: PairingOffer { PairingOffer(identifier: identifier, key: key) }
    private(set) var port: UInt16?
    // The picture is a second grant to the same iPad. The operator can withdraw
    // it at any time, and it never outlives the pose grant.
    private(set) var view: ViewHost?
    private(set) var isViewAllowed = true
    private var viewOffer: ViewOffer?
    private(set) var extracted = ViewSource()
    let generation = UInt64.random(in: 1...UInt64.max)
    private let queue: DispatchQueue
    private let maximumAge: UInt64
    private var lastRead: PoseMeasurement?
    var guide = MotionGuide()
    private var mark: PoseMeasurement?
    private var ages: [UInt64] = []
    private var nextAge = 0
    private static let capacity = 300
    private(set) var statistics = ""

    // The next network reply can arrive between the GUI reading the
    // calibration pose and confirming that the camera accepted it.
    func readPose() -> TimedPose? {
        lastRead = pose?.measurement
        return pose
    }

    func calibrate() {
        guide.resume(lastRead)
        mark = lastRead
        ages.removeAll(keepingCapacity: true)
        nextAge = 0
        statistics = ""
    }

    // Remember which physical motion the next drawn image will show.
    func extract(now: UInt64) {
        guard let pose else { extracted = ViewSource(); return }
        extracted = ViewSource(captureUs: pose.measurement.captureUs, ageUs: now - pose.captureUs, extractedUs: now)
    }

    func allowView(_ isAllowed: Bool) {
        isViewAllowed = isAllowed
        view?.allow(isAllowed)
    }

    // Count only the samples used at view extraction. Arrival times do not
    // include time spent servicing another viewport's pending submission.
    func measure(now: UInt64) {
        guard let pose, let mark, mark.origin == pose.measurement.origin else { return }
        guide.extract(pose.measurement)
        if ages.count < Self.capacity {
            ages.append(now - pose.captureUs)
        } else {
            ages[nextAge] = now - pose.captureUs
        }
        nextAge = (nextAge + 1) % Self.capacity
        let sorted = ages.sorted()
        let median = sorted[(sorted.count - 1) / 2]
        let high = sorted[(95 * sorted.count - 1) / 100]
        let distance = simd_distance(mark.position, pose.measurement.position)
        let rotation = simd_quatf(vector: mark.rotation).inverse * simd_quatf(vector: pose.measurement.rotation)
        let degrees = 2 * atan2(simd_length(rotation.imag), abs(rotation.real)) * 180 / Float.pi
        statistics = String(format: " · %.3f m · %.2f° · age p50/p95 %.1f/%.1f ms (%d)",
                            distance, degrees, Double(median) / 1000, Double(high) / 1000, ages.count)
    }

    private var admission = PoseAdmission()
    private var listener: NWListener?
    private var link: PoseLink?
    private var deadline: ContinuousClock.Instant
    private var sequence: UInt64 = 0
    private var isFrameDriven = false
    var secondsRemaining: UInt64 {
        let remaining = ContinuousClock.now.duration(to: deadline).components
        return UInt64(max(0, remaining.seconds + (remaining.attoseconds > 0 ? 1 : 0)))
    }

    init(maximumAge: UInt64, queue: DispatchQueue = .main) {
        self.queue = queue
        self.maximumAge = maximumAge
        deadline = .now + .seconds(PosePolicy.pairingSeconds)
        key = (0..<PosePolicy.keyBytes).map { _ in String(format: "%02x", UInt8.random(in: .min ... .max)) }.joined()
        guard let parameters = PosePolicy.parameters(key: key),
              let listener = try? NWListener(using: parameters) else {
            end("Cannot listen. Check Local Network access.")
            return
        }
        self.listener = listener
        viewOffer = offer.view
        // Publish only a random service name. The key stays in the visual offer.
        listener.service = NWListener.Service(name: offer.serviceName, type: PairingOffer.serviceType, domain: "local.")
        listener.stateUpdateHandler = { [weak self] state in
            guard let self, self.phase == .listening else { return }
            switch state {
            case .ready:
                self.port = self.listener?.port?.rawValue
            case .failed, .waiting:
                self.end("Allow Local Network access in System Settings.")
            default: break
            }
        }
        listener.newConnectionHandler = { [weak self] connection in
            guard let self, self.phase == .listening, self.link == nil,
                  self.checkDeadline() else { connection.forceCancel(); return }
            self.accept(connection)
        }
        listener.start(queue: queue)
        checkTimer()
    }

    private func accept(_ connection: NWConnection) {
        let candidate = PoseLink(connection)
        link = candidate
        candidate.onEnd = { [weak self] in
            guard let self else { return }
            self.end(self.phase == .listening ? "Connection failed or code rejected." : "Tracker disconnected.")
        }
        candidate.onReady = { [weak self] in
            guard let self, self.checkDeadline() else { return }
            self.listener?.cancel()
            self.listener = nil
            self.key = ""
            self.phase = .approval
            self.status = "2 of 4 · Match \(self.offer.recipient) on the iPad before approving. " +
                "It can then move this camera and, with Show on iPad, watch it."
        }
        candidate.start(on: queue)
    }

    @discardableResult
    func checkDeadline(at time: ContinuousClock.Instant = .now) -> Bool {
        guard phase != .ended else { return false }
        guard time < deadline else {
            end(phase == .sharing ? "Tracker unreachable." : "Pairing expired.")
            return false
        }
        return true
    }

    private func checkTimer() {
        queue.asyncAfter(deadline: .now() + 1) { [weak self] in
            if self?.checkDeadline() == true { self?.checkTimer() }
        }
    }

    func approve() {
        guard phase == .approval, checkDeadline() else { return }
        phase = .waiting
        status = "3 of 4 · Tap Start sharing pose on iPad for \(offer.recipient)."
        if let viewOffer { view = ViewHost(offer: viewOffer, generation: generation, isAllowed: isViewAllowed) }
        poll()
    }

    private func poll() {
        guard let link, checkDeadline() else { return }
        let request = PoseRequest(generation: generation, sequence: sequence, sentUs: PosePolicy.now(),
                                  waitForFrame: isFrameDriven ? true : nil)
        link.send(request)
        link.receive(PoseReply.self) { [weak self] reply in
            guard let self, self.checkDeadline() else { return }
            let now = PosePolicy.now()
            if self.phase == .waiting {
                guard reply.request == request, reply.measurement == nil, (reply.waitedUs ?? 0) == 0 else {
                    self.end("Invalid start acknowledgement.")
                    return
                }
                self.isFrameDriven = reply.waitedUs != nil
                self.phase = .sharing
                self.status = "Sharing · \(self.offer.recipient)"
            } else {
                self.expireSample(now: now)
                switch self.admission.admit(reply, for: request, now: now, maxAge: self.maximumAge) {
                case .accepted(let value):
                    if let old = self.pose, old.measurement.origin != value.measurement.origin {
                        self.hold(.originChanged)
                    }
                    self.guide.receive(value.measurement)
                    self.pose = value
                    let wake = self.wakeConsumer
                    self.wakeConsumer = nil
                    wake?()
                case .lost:
                    self.hold(reply.measurement == nil ? .trackingUnavailable : .late)
                    self.discarded += 1
                case .rejected: self.discarded += 1
                case .repeated: break
                }
            }
            self.deadline = .now + .seconds(PosePolicy.idleSeconds)
            self.sequence += 1
            // Arm the next request before the next sensor update, bounding
            // request frequency even if the sender replies immediately.
            let elapsed = now - request.sentUs
            let delay: DispatchTimeInterval = self.isFrameDriven
                ? .microseconds(Int(PosePolicy.minimumRequestUs - min(elapsed, PosePolicy.minimumRequestUs)))
                : .milliseconds(PosePolicy.pollMilliseconds)
            self.queue.asyncAfter(deadline: .now() + delay) { [weak self] in
                self?.poll()
            }
        }
    }

    func expireSample(now: UInt64) {
        if let pose, now - pose.captureUs > maximumAge - pose.uncertaintyUs { hold(.late) }
    }

    private func hold(_ reason: HoldReason) {
        lastHold = reason
        guide.hold(trackingUnavailable: reason == .trackingUnavailable)
        if pose != nil { holds += 1 }
        pose = nil
    }

    func end(_ reason: String) {
        guard phase != .ended else { return }
        phase = .ended
        wakeConsumer = nil
        listener?.cancel()
        listener = nil
        link?.close()
        link = nil
        key = ""
        view?.end()
        view = nil
        viewOffer = nil
        extracted = ViewSource()
        hold(.disconnected)
        statistics = ""
        guide = MotionGuide()
        status = reason + " Choose Pair iPad to show a fresh code."
    }
}
