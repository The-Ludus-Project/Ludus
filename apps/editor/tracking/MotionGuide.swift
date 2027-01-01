import Foundation
import simd

// Local rehearsal only. The guide observes authenticated poses. It cannot
// move the camera, grant access, rebase a shot or start sharing.
struct MotionGuide {
    enum Step: Equatable {
        case idle, move(Int), cover, reset, finished
        case setup, outward, returning, results, interrupted
    }

    private static let moves = [
        "Slide the iPad sideways without turning. Watch the shot offset below.",
        "Lift the iPad straight up without tilting.",
        "Move the iPad toward the subject without tilting. Watch Forward below.",
        "Pan by turning to look left or right.",
        "Tilt the top edge toward or away from you.",
        "Roll by turning the screen like a steering wheel."
    ]
    private static let repeats = 10
    private static let travel: Float = 0.50
    private static let pause = 2 * PosePolicy.microseconds
    private(set) var step = Step.idle
    private var pendingFrame: PoseMeasurement?
    private var reference: PoseMeasurement?
    private var resting: PoseMeasurement?
    private var elapsed: UInt64 = 0
    private var completed = 0
    private var worstTravel: Float = 0
    private var worstReturn: Float = 0
    private var worstAngle: Float = 0
    private var distance: Float = 0
    private var angle: Float = 0
    private var isOffLine = false
    private var needsUpright = false
    private var lostOrigin: UInt64?
    private var hadTrackingLoss = false

    var prompt: String {
        switch step {
        case .idle: return ""
        case .move(let index):
            if needsUpright { return "Point the rear camera ahead, with the screen upright." }
            return "Move \(index + 1) of \(Self.moves.count)  ·  \(Self.moves[index])"
        case .cover:
            return "Recovery 1 of 2  ·  Cover the rear camera until the shot pauses, then uncover it."
        case .reset:
            return "Recovery 2 of 2  ·  Tap Reset tracking on the iPad. The shot should pause again."
        case .finished:
            return "Check complete  ·  Six movements detected. Check that resuming kept the same framing."
        case .setup:
            if needsUpright { return "Stand the iPad upright at A with the rear camera facing the room, then set mark A." }
            return "Place tape marks A and B 50 cm apart on a table, B on the right. Hold the iPad upright with its left edge at A and the rear camera facing the room."
        case .outward, .returning:
            let target = step == .outward ? "right to B" : "back to A"
            let instruction: String
            if resting != nil {
                let remaining = (Self.pause - elapsed + PosePolicy.microseconds - 1) / PosePolicy.microseconds
                instruction = "Stay still at \(step == .outward ? "B" : "A") for \(remaining) s"
            } else if isOffLine {
                instruction = "Line up with the tape and slide sideways"
            } else if angle > 5 {
                instruction = "Turn back to the starting angle"
            } else {
                instruction = "Slide \(target) without turning"
            }
            return String(format: "Trip %d of %d  ·  %@  ·  %.1f cm from A  ·  %.1f°", completed + 1,
                          Self.repeats, instruction, distance * 100, angle)
        case .results:
            let met = worstTravel <= 0.03 && worstReturn <= 0.02 && worstAngle <= 2
            return String(format: "%d trips  ·  %@  ·  Max travel error %.1f cm  ·  Max return drift %.1f cm / %.1f°",
                          completed, met ? "Within targets" : "Outside targets",
                          worstTravel * 100, worstReturn * 100, worstAngle)
        case .interrupted:
            return "Measurement interrupted. End the check and set mark A again. The previous zero is no longer valid."
        }
    }

    mutating func beginMovement() {
        self = MotionGuide()
        step = .move(0)
    }

    mutating func beginTravel() {
        self = MotionGuide()
        step = .setup
    }

    mutating func setMark(_ sample: PoseMeasurement) {
        guard step == .setup else { return }
        let forward = simd_quatf(vector: sample.rotation).act([0, 0, -1])
        needsUpright = abs(forward.y) > 0.5
        guard !needsUpright else { return }
        reference = sample
        step = .outward
    }

    mutating func hold(trackingUnavailable: Bool) {
        hadTrackingLoss = hadTrackingLoss || trackingUnavailable
        pendingFrame = nil
        if step == .outward || step == .returning { step = .interrupted }
        if lostOrigin == nil { lostOrigin = reference?.origin }
        reference = nil
        resting = nil
    }

    mutating func resume(_ sample: PoseMeasurement?) {
        pendingFrame = nil
        guard let sample else { return }
        if let origin = lostOrigin {
            if step == .cover && hadTrackingLoss { step = .reset }
            else if step == .reset && origin != sample.origin { step = .finished }
        }
        lostOrigin = nil
        hadTrackingLoss = false
        reference = sample
    }

    private static func degrees(_ rotation: simd_quatf) -> Float {
        2 * atan2(simd_length(rotation.imag), abs(rotation.real)) * 180 / .pi
    }

    // The travel check measures physical rests at sensor cadence. The six
    // movement prompts only count poses that reached the displayed raster.
    mutating func receive(_ sample: PoseMeasurement) {
        if step == .outward || step == .returning { observe(sample) }
    }

    mutating func extract(_ sample: PoseMeasurement) {
        if case .move = step { pendingFrame = sample }
    }

    mutating func publish() {
        guard let sample = pendingFrame else { return }
        pendingFrame = nil
        observe(sample)
    }

    private mutating func observe(_ sample: PoseMeasurement) {
        guard lostOrigin == nil else { return }
        switch step {
        case .move, .outward, .returning: break
        default: return
        }
        guard let start = reference else { reference = sample; return }
        guard start.origin == sample.origin else { hold(trackingUnavailable: false); return }
        guard sample.captureUs > start.captureUs else { return }
        let offset = sample.position - start.position
        let initial = simd_quatf(vector: start.rotation)
        let rotation = simd_quatf(vector: sample.rotation) * initial.inverse
        if case .move(let index) = step {
            // ARKit's camera axes rotate with the device. Project the optical
            // axis onto the floor so upright portrait and landscape both work.
            let up = SIMD3<Float>(0, 1, 0)
            let axis = initial.act([0, 0, -1])
            let side = simd_cross(axis, up)
            needsUpright = simd_length(side) < 0.5
            if needsUpright { reference = sample; return }
            let right = simd_normalize(side)
            let forward = simd_cross(up, right)
            let directions = [right, up, forward, up, right, forward]
            let direction = directions[index]
            let moved = index < 3 ? abs(simd_dot(offset, direction)) >= 0.08
                : abs(simd_dot(rotation.imag, direction)) >= sin(Float.pi / 36)
            if moved {
                step = index + 1 == Self.moves.count ? .cover : .move(index + 1)
                reference = sample
            }
            return
        }

        distance = simd_length(offset)
        angle = Self.degrees(rotation)
        // Broad endpoint zones keep out-of-budget measurements observable.
        // Never count a transit, duplicate timestamp or gap as a two-second rest.
        let right = simd_normalize(simd_cross(initial.act([0, 0, -1]), SIMD3<Float>(0, 1, 0)))
        let along = simd_dot(offset, right)
        isOffLine = simd_length(offset - along * right) > 0.10 || along < -0.15
        let nearEnd = !isOffLine && (step == .outward ? abs(along - Self.travel) <= 0.15 : distance <= 0.15)
        guard nearEnd && angle <= 5 else { resting = nil; elapsed = 0; return }
        guard let last = resting, sample.captureUs >= last.captureUs,
              simd_distance(last.position, sample.position) <= 0.01,
              Self.degrees(simd_quatf(vector: last.rotation).inverse * simd_quatf(vector: sample.rotation)) <= 2
        else { resting = sample; elapsed = 0; return }
        elapsed = sample.captureUs - last.captureUs
        guard elapsed >= Self.pause else { return }
        resting = nil
        elapsed = 0
        if step == .outward {
            worstTravel = max(worstTravel, abs(distance - Self.travel))
            step = .returning
        } else {
            worstReturn = max(worstReturn, distance)
            worstAngle = max(worstAngle, angle)
            completed += 1
            step = completed == Self.repeats ? .results : .outward
        }
    }
}
