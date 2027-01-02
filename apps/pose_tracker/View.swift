import Foundation

// The viewfinder protocol, pacing and staleness rules shared by the Mac and the
// iPad. Keep this file free of Apple-only frameworks: the rules run without a
// network, codec or device in ViewChecks.swift.
//
// The picture travels apart from the pose. It has its own key, connection and
// queue, so a slow or lost picture never delays tracking. Version 1 fixes the
// role (watch one camera), codec, record layout and size limits.
enum ViewPolicy {
    static let version = 1
    static let role = "view"
    static let format = "h264"
    static let maximumWidth = 1920
    static let maximumHeight = 1080
    static let maximumPayloadBytes = 1 << 20
    // Frames accepted for encoding and not yet decoded on the viewer. One more
    // image can wait in the mailbox, where a newer one replaces it.
    static let window = 3
    // A picture older than this is stale on both devices.
    static let stallUs: UInt64 = 500_000
    // A viewer that acknowledges nothing for this long loses its connection only.
    static let expiryUs: UInt64 = 3_000_000
    // Finding the Mac over a nearby peer link can take several seconds.
    static let connectionUs: UInt64 = 12_000_000
    static let helloSeconds = 5
    static let serviceMilliseconds = 250
    static let statisticsCapacity = 300
    static let bytesPerPixel = 4
}

/// Sent once by the viewer after TLS authentication.
struct ViewHello: Codable, Equatable {
    var version = ViewPolicy.version
    var role = ViewPolicy.role
    var generation: UInt64
    var formats = [ViewPolicy.format]
    var maximumWidth = ViewPolicy.maximumWidth
    var maximumHeight = ViewPolicy.maximumHeight

    func refusal(for generation: UInt64) -> ViewRefusal? {
        if version != ViewPolicy.version || role != ViewPolicy.role { return .version }
        if self.generation != generation { return .session }
        if !formats.contains(ViewPolicy.format) { return .format }
        if maximumWidth < ViewPolicy.maximumWidth || maximumHeight < ViewPolicy.maximumHeight { return .size }
        return nil
    }
}

enum ViewRefusal: String, Codable, CaseIterable {
    case version, session, format, size
    // The only reason that can pass without a new build or pairing.
    case off

    /// What the operator holding the iPad can do.
    var trackerRepair: String {
        switch self {
        case .version: return "Ludus Tracker and the Mac Editor use different viewfinder versions. Build both from the same checkout."
        case .session: return "This picture belongs to an earlier pairing. Choose Pair iPad on the Mac and scan again."
        case .format: return "This iPad and the Mac share no video format. Build Ludus Tracker and the Editor from the same checkout."
        case .size: return "This iPad cannot accept the Mac picture size. Watch the monitor on the Mac."
        case .off: return "Turn on Show on iPad in Virtual Camera on the Mac to see the shot. Tracking continues."
        }
    }

    /// What the person at the Mac can do.
    var hostRepair: String {
        switch self {
        case .version: return "Refused: the iPad uses another viewfinder version. Rebuild Ludus Tracker from this checkout."
        case .session: return "Refused: the viewer belongs to an earlier pairing. Pair the iPad again."
        case .format: return "Refused: the iPad does not support H.264. Rebuild Ludus Tracker from this checkout."
        case .size: return "Refused: the iPad cannot accept this picture size."
        case .off: return ""
        }
    }
}

/// The host's only answer to a hello. A newer host can send a reason this
/// version does not know, so the reason stays text until it is shown.
struct ViewWelcome: Codable, Equatable {
    var version = ViewPolicy.version
    var camera: String
    var refusal: String?

    var repair: String? {
        guard let refusal else { return version == ViewPolicy.version ? nil : ViewRefusal.version.trackerRepair }
        return ViewRefusal(rawValue: refusal)?.trackerRepair ??
            "The Mac refused this viewfinder. Build Ludus Tracker and the Editor from the same checkout."
    }
}

/// Where a drawn image came from. Capture time stays on the tracker's clock:
/// subtracting it from the tracker's display time needs no clock estimate.
struct ViewSource: Equatable {
    var captureUs: UInt64 = 0
    var ageUs: UInt64 = 0
    var extractedUs: UInt64 = 0
}

/// Fixed little-endian prefix of every host record. The encoded picture follows.
struct ViewHeader: Equatable {
    static let bytes = 64
    private static let frameKind: UInt8 = 1
    private static let keyframeFlag: UInt8 = 1

    var isKeyframe = false
    var payloadBytes: UInt32 = 0
    var generation: UInt64 = 0
    var sequence: UInt64 = 0
    /// World revision the host drew.
    var revision: UInt64 = 0
    /// Tracker clock of the pose behind this image. Zero marks a held shot.
    var captureUs: UInt64 = 0
    /// Host durations: pose age at extraction, drawing, waiting for a slot, encoding.
    var ageUs: UInt32 = 0
    var renderUs: UInt32 = 0
    var queueUs: UInt32 = 0
    var encodeUs: UInt32 = 0
    var width: UInt16 = 0
    var height: UInt16 = 0

    init() {}

    init?(_ data: Data) {
        guard data.count == Self.bytes else { return nil }
        var reader = ViewReader(data)
        guard reader.read(UInt8.self) == Self.frameKind, let flags = reader.read(UInt8.self),
              flags & ~Self.keyframeFlag == 0, reader.read(UInt16.self) == 0,
              let payloadBytes = reader.read(UInt32.self), let generation = reader.read(UInt64.self),
              let sequence = reader.read(UInt64.self), let revision = reader.read(UInt64.self),
              let captureUs = reader.read(UInt64.self), let ageUs = reader.read(UInt32.self),
              let renderUs = reader.read(UInt32.self), let queueUs = reader.read(UInt32.self),
              let encodeUs = reader.read(UInt32.self), let width = reader.read(UInt16.self),
              let height = reader.read(UInt16.self), reader.read(UInt32.self) == 0 else { return nil }
        guard payloadBytes > 0, payloadBytes <= ViewPolicy.maximumPayloadBytes, generation > 0, sequence > 0,
              width > 0, width <= ViewPolicy.maximumWidth,
              height > 0, height <= ViewPolicy.maximumHeight else { return nil }
        isKeyframe = flags & Self.keyframeFlag != 0
        self.payloadBytes = payloadBytes
        self.generation = generation
        self.sequence = sequence
        self.revision = revision
        self.captureUs = captureUs
        self.ageUs = ageUs
        self.renderUs = renderUs
        self.queueUs = queueUs
        self.encodeUs = encodeUs
        self.width = width
        self.height = height
    }

    var data: Data {
        var data = Data(capacity: Self.bytes)
        data.appendLittleEndian(Self.frameKind)
        data.appendLittleEndian(isKeyframe ? Self.keyframeFlag : UInt8(0))
        data.appendLittleEndian(UInt16(0))
        data.appendLittleEndian(payloadBytes)
        data.appendLittleEndian(generation)
        data.appendLittleEndian(sequence)
        data.appendLittleEndian(revision)
        data.appendLittleEndian(captureUs)
        data.appendLittleEndian(ageUs)
        data.appendLittleEndian(renderUs)
        data.appendLittleEndian(queueUs)
        data.appendLittleEndian(encodeUs)
        data.appendLittleEndian(width)
        data.appendLittleEndian(height)
        data.appendLittleEndian(UInt32(0))
        return data
    }

    /// Saturate a duration instead of wrapping or trapping on a long pause.
    static func duration(from start: UInt64, to end: UInt64) -> UInt32 {
        end > start ? UInt32(clamping: end - start) : 0
    }
}

extension Data {
    mutating func appendLittleEndian<T: FixedWidthInteger>(_ value: T) {
        Swift.withUnsafeBytes(of: value.littleEndian) { append(contentsOf: $0) }
    }
}

/// Bounded reads over untrusted bytes. Every method fails without moving past the end.
struct ViewReader {
    private let data: Data
    private var offset: Data.Index

    init(_ data: Data) {
        self.data = data
        offset = data.startIndex
    }

    var remaining: Int { data.endIndex - offset }

    mutating func read<T: FixedWidthInteger>(_ type: T.Type) -> T? {
        let count = MemoryLayout<T>.size
        guard remaining >= count else { return nil }
        var value = T.zero
        withUnsafeMutableBytes(of: &value) { _ = data.copyBytes(to: $0, from: offset..<(offset + count)) }
        offset += count
        return T(littleEndian: value)
    }

    mutating func readBytes(_ count: Int) -> Data? {
        guard count >= 0, remaining >= count else { return nil }
        defer { offset += count }
        return data.subdata(in: offset..<(offset + count))
    }
}

/// One H.264 access unit. Keyframes repeat both parameter sets, so a decoder can
/// start at any keyframe. Units keep the four-byte big-endian lengths that
/// VideoToolbox reads and writes.
struct ViewPicture: Equatable {
    static let unitLengthBytes = 4
    private static let setCount = 2

    /// Sequence and picture parameter sets. Empty unless this is a keyframe.
    var parameterSets: [Data] = []
    var units = Data()

    init(parameterSets: [Data], units: Data) {
        self.parameterSets = parameterSets
        self.units = units
    }

    init?(_ payload: Data, isKeyframe: Bool) {
        var reader = ViewReader(payload)
        if isKeyframe {
            for _ in 0..<Self.setCount {
                guard let count = reader.read(UInt16.self), count > 0,
                      let set = reader.readBytes(Int(count)) else { return nil }
                parameterSets.append(set)
            }
        }
        guard let rest = reader.readBytes(reader.remaining), Self.hasCompleteUnits(rest) else { return nil }
        units = rest
    }

    func encode() -> Data? {
        guard parameterSets.isEmpty || parameterSets.count == Self.setCount, Self.hasCompleteUnits(units) else { return nil }
        var payload = Data()
        for set in parameterSets {
            guard !set.isEmpty, set.count <= Int(UInt16.max) else { return nil }
            payload.appendLittleEndian(UInt16(set.count))
            payload.append(set)
        }
        payload.append(units)
        return payload.count <= ViewPolicy.maximumPayloadBytes ? payload : nil
    }

    /// The decoder trusts the embedded lengths. Check them before it reads any.
    static func hasCompleteUnits(_ units: Data) -> Bool {
        var reader = ViewReader(units)
        guard reader.remaining > 0 else { return false }
        while reader.remaining > 0 {
            guard let length = reader.read(UInt32.self).map({ UInt32(bigEndian: UInt32(littleEndian: $0)) }),
                  length > 0, Int(length) <= reader.remaining,
                  reader.readBytes(Int(length)) != nil else { return false }
        }
        return true
    }
}

/// Sent by the viewer after every record, decoded or not. Releasing the host's
/// window here, and nowhere else, bounds what a slow viewer can queue.
struct ViewReceipt: Codable, Equatable {
    struct Shown: Codable, Equatable {
        var sequence: UInt64
        var receivedUs: UInt64
        var decodedUs: UInt64
        var displayedUs: UInt64

        var isOrdered: Bool { receivedUs <= decodedUs && decodedUs <= displayedUs }
    }

    var sequence: UInt64
    /// The decoder lost its reference picture and needs a complete one.
    var needsKeyframe = false
    /// The latest displayed picture that no earlier receipt reported.
    var shown: Shown?
}

/// The newest image waiting for an encoder slot. The drawing thread replaces it
/// without waiting for the network, codec or viewer.
final class ViewMailbox<Item> {
    private let lock = NSLock()
    private var item: Item?
    private var isOpen = false
    private var isScheduled = false
    private var replaced: UInt64 = 0

    private func locked<T>(_ body: () -> T) -> T {
        lock.lock()
        defer { lock.unlock() }
        return body()
    }

    /// Images replaced before encoding since the mailbox last opened.
    var dropped: UInt64 { locked { replaced } }
    /// False without a viewer, so the caller can skip copying the image.
    var canAccept: Bool { locked { isOpen } }
    var isEmpty: Bool { locked { item == nil } }

    func open() {
        locked {
            isOpen = true
            item = nil
            replaced = 0
        }
    }

    func close() {
        locked {
            isOpen = false
            item = nil
        }
    }

    /// Returns true when the caller must schedule one delivery on the owner's queue.
    func put(_ next: Item) -> Bool {
        locked {
            guard isOpen else { return false }
            if item != nil { replaced += 1 }
            item = next
            defer { isScheduled = true }
            return !isScheduled
        }
    }

    func beginDelivery() { locked { isScheduled = false } }

    func take() -> Item? {
        locked {
            defer { item = nil }
            return item
        }
    }
}

/// Admission to the encoder. Owned by the host's view queue.
struct ViewPacer {
    struct Slot: Equatable {
        let sequence: UInt64
        let isKeyframe: Bool
    }

    private var flights: [(sequence: UInt64, startUs: UInt64)] = []
    private var sequence: UInt64 = 0
    private var needsKeyframe = true

    var inFlight: Int { flights.count }

    func waited(now: UInt64) -> UInt64 {
        guard let oldest = flights.first, now > oldest.startUs else { return 0 }
        return now - oldest.startUs
    }

    func isStalled(now: UInt64) -> Bool { waited(now: now) >= ViewPolicy.stallUs }
    func hasExpired(now: UInt64) -> Bool { waited(now: now) >= ViewPolicy.expiryUs }

    /// Nil leaves the newest image in the mailbox until a receipt frees a slot.
    mutating func begin(now: UInt64) -> Slot? {
        guard flights.count < ViewPolicy.window, !isStalled(now: now) else { return nil }
        sequence += 1
        flights.append((sequence, now))
        defer { needsKeyframe = false }
        return Slot(sequence: sequence, isKeyframe: needsKeyframe)
    }

    /// The encoder produced no record for this slot.
    mutating func abandon(_ sequence: UInt64) {
        flights.removeAll { $0.sequence == sequence }
        needsKeyframe = true
    }

    /// False means the viewer acknowledged a record it was never sent.
    mutating func acknowledge(_ receipt: ViewReceipt) -> Bool {
        guard let index = flights.firstIndex(where: { $0.sequence == receipt.sequence }) else { return false }
        flights.remove(at: index)
        if receipt.needsKeyframe { needsKeyframe = true }
        return true
    }
}

/// Nearest-rank percentiles over the last measurements, as the pose link reports them.
struct LatencyWindow {
    private var values: [UInt64] = []
    private var next = 0

    var count: Int { values.count }

    mutating func add(_ value: UInt64) {
        if values.count < ViewPolicy.statisticsCapacity {
            values.append(value)
        } else {
            values[next] = value
        }
        next = (next + 1) % ViewPolicy.statisticsCapacity
    }

    func percentile(_ percent: Int) -> UInt64 {
        guard !values.isEmpty else { return 0 }
        return values.sorted()[max(0, (percent * values.count - 1) / 100)]
    }

    var summary: String {
        String(format: "%.1f/%.1f", Double(percentile(50)) / 1000, Double(percentile(95)) / 1000)
    }
}

/// Follows each tracked image from the physical motion to the iPad display.
/// Held images carry no motion and are left out.
struct ViewTrace {
    private var sent: [ViewHeader] = []
    private var displayed: [UInt64] = []
    private(set) var motion = LatencyWindow()
    private(set) var age = LatencyWindow()
    private(set) var render = LatencyWindow()
    private(set) var queue = LatencyWindow()
    private(set) var encode = LatencyWindow()
    private(set) var transport = LatencyWindow()
    private(set) var decode = LatencyWindow()
    private(set) var display = LatencyWindow()

    mutating func send(_ header: ViewHeader) {
        sent.append(header)
        // A displayed report can trail its receipt by one frame.
        if sent.count > 2 * ViewPolicy.window { sent.removeFirst() }
    }

    /// False rejects a report with impossible times. An old sequence is ignored.
    mutating func show(_ shown: ViewReceipt.Shown) -> Bool {
        guard shown.isOrdered else { return false }
        guard let index = sent.firstIndex(where: { $0.sequence == shown.sequence }) else { return true }
        let header = sent[index]
        sent.removeSubrange(...index)
        guard header.captureUs != 0 else { return true }
        guard shown.receivedUs >= header.captureUs else { return false }
        displayed.append(shown.displayedUs)
        if displayed.count > ViewPolicy.statisticsCapacity { displayed.removeFirst() }
        motion.add(shown.displayedUs - header.captureUs)
        age.add(UInt64(header.ageUs))
        render.add(UInt64(header.renderUs))
        queue.add(UInt64(header.queueUs))
        encode.add(UInt64(header.encodeUs))
        // What the two clocks cannot attribute to a host stage. It carries the
        // pose link's clock uncertainty and never goes below zero.
        let host = [header.ageUs, header.renderUs, header.queueUs, header.encodeUs].reduce(UInt64(0)) { $0 + UInt64($1) }
        let arrival = shown.receivedUs - header.captureUs
        transport.add(arrival > host ? arrival - host : 0)
        decode.add(shown.decodedUs - shown.receivedUs)
        display.add(shown.displayedUs - shown.decodedUs)
        return true
    }

    var framesPerSecond: Double {
        guard let first = displayed.first, let last = displayed.last, last > first else { return 0 }
        return Double(displayed.count - 1) * 1_000_000 / Double(last - first)
    }

    var summary: String {
        guard motion.count > 0 else { return "" }
        let rate = String(format: "%.0f", framesPerSecond)
        return "motion to iPad display p50/p95 \(motion.summary) ms (\(motion.count)) · \(rate) fps" +
            " · pose age \(age.summary) · draw \(render.summary) · wait \(queue.summary)" +
            " · encode \(encode.summary) · network \(transport.summary)" +
            " · decode \(decode.summary) · display \(display.summary)"
    }
}

/// Admission and staleness on the iPad. Owned by the viewer's queue.
struct ViewReceiver {
    enum Action: Equatable { case decode, skip, close }
    enum Status: Equatable { case waiting, live, paused, stalled }

    private let generation: UInt64
    private var sequence: UInt64 = 0
    private var shownSequence: UInt64 = 0
    private var freshUs: UInt64 = 0
    private var isPaused = false
    private(set) var needsKeyframe = true

    init(generation: UInt64) { self.generation = generation }

    mutating func receive(_ header: ViewHeader) -> Action {
        guard header.generation == generation, header.sequence > sequence else { return .close }
        sequence = header.sequence
        if header.isKeyframe { needsKeyframe = false }
        return needsKeyframe ? .skip : .decode
    }

    /// Decode nothing more until a complete picture arrives.
    mutating func loseDecoder() { needsKeyframe = true }

    /// False when a newer picture is already on screen.
    mutating func show(_ header: ViewHeader, displayedUs: UInt64) -> Bool {
        guard header.sequence > shownSequence else { return false }
        shownSequence = header.sequence
        isPaused = header.captureUs == 0
        // Pictures that queued behind an outage are old on arrival. Draw them,
        // but stay stalled until the shot catches up with the operator.
        if isPaused || (displayedUs >= header.captureUs && displayedUs - header.captureUs < ViewPolicy.stallUs) {
            freshUs = displayedUs
        }
        return true
    }

    func status(now: UInt64) -> Status {
        guard shownSequence != 0 else { return .waiting }
        // The display time is the next refresh, slightly in the future.
        if now > freshUs, now - freshUs >= ViewPolicy.stallUs { return .stalled }
        return isPaused ? .paused : .live
    }
}
