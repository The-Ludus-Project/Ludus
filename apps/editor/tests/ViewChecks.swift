import Foundation
#if canImport(LudusPoseHost)
@testable import LudusPoseHost
#endif

// Viewfinder rules that need no network, codec or Apple framework. The Mac runs
// them in ludus_pose_link_tests. Swift on Linux can run them as well:
// see docs/architecture/virtual-camera.md#check-the-viewfinder.
enum ViewChecks {
    static func run() {
        checkHello()
        checkHeader()
        checkPicture()
        checkMailbox()
        checkSlowViewer()
        checkTrace()
        checkStaleness()
    }

    private static func checkHello() {
        let hello = ViewHello(generation: 7)
        precondition(hello.refusal(for: 7) == nil)
        precondition(hello.refusal(for: 8) == .session)
        var changed = hello
        changed.version = 2
        precondition(changed.refusal(for: 7) == .version)
        changed = hello
        changed.role = "pose"
        precondition(changed.refusal(for: 7) == .version)
        changed = hello
        changed.formats = ["av1"]
        precondition(changed.refusal(for: 7) == .format)
        changed = hello
        changed.maximumWidth = 320
        precondition(changed.refusal(for: 7) == .size)
        // Every refusal names a repair on both devices, including one from a newer host.
        for refusal in ViewRefusal.allCases {
            precondition(!refusal.hostRepair.isEmpty || refusal == .off)
            precondition(ViewWelcome(camera: "Camera", refusal: refusal.rawValue).repair == refusal.trackerRepair)
        }
        precondition(ViewWelcome(camera: "Camera").repair == nil)
        precondition(ViewWelcome(camera: "Camera", refusal: "later").repair?.contains("same checkout") == true)
        precondition(ViewWelcome(version: 2, camera: "Camera").repair == ViewRefusal.version.trackerRepair)
    }

    static func makeHeader(_ sequence: UInt64, captureUs: UInt64 = 0, isKeyframe: Bool = false) -> ViewHeader {
        var header = ViewHeader()
        header.isKeyframe = isKeyframe
        header.payloadBytes = 5
        header.generation = 9
        header.sequence = sequence
        header.revision = 12
        header.captureUs = captureUs
        header.ageUs = 20_000
        header.renderUs = 10_000
        header.queueUs = 1_000
        header.encodeUs = 4_000
        header.width = 640
        header.height = 360
        return header
    }

    private static func checkHeader() {
        let header = makeHeader(3, captureUs: 1_234_567, isKeyframe: true)
        let data = header.data
        precondition(data.count == ViewHeader.bytes && ViewHeader(data) == header)
        // A slice keeps its parent's indices.
        precondition(ViewHeader((Data([1, 2, 3]) + data).dropFirst(3)) == header)
        precondition(ViewHeader(data.dropLast()) == nil && ViewHeader(data + [0]) == nil)
        let invalid: [(Int, [UInt8])] = [
            (0, [2]),                       // unknown record
            (1, [2]),                       // unknown flag
            (2, [1]),                       // reserved
            (4, [0, 0, 0, 0]),              // no picture
            (4, [1, 0, 16, 0]),             // above the payload limit
            (8, [0]), (16, [0]),            // no session or sequence
            (56, [0, 0]), (56, [0x81, 7]),  // width 0 and 1921
            (58, [0, 0]), (58, [0x39, 4]),  // height 0 and 1081
            (60, [1]),                      // reserved
        ]
        for (offset, bytes) in invalid {
            var changed = data
            for (index, byte) in bytes.enumerated() { changed[offset + index] = byte }
            precondition(ViewHeader(changed) == nil, "accepted invalid header at \(offset)")
        }
        precondition(ViewHeader.duration(from: 5, to: 3) == 0)
        precondition(ViewHeader.duration(from: 0, to: .max) == .max)
    }

    private static func checkPicture() {
        let units = Data([0, 0, 0, 2, 65, 66, 0, 0, 0, 1, 67])
        let picture = ViewPicture(parameterSets: [Data([1, 2, 3]), Data([4])], units: units)
        guard let payload = picture.encode() else { fatalError("valid picture refused") }
        precondition(ViewPicture(payload, isKeyframe: true) == picture)
        let delta = ViewPicture(parameterSets: [], units: units)
        precondition(delta.encode() == units && ViewPicture(units, isKeyframe: false) == delta)
        // No prefix of a picture may decode, and no truncation may read past the end.
        for count in 0..<payload.count {
            if let partial = ViewPicture(payload.prefix(count), isKeyframe: true) {
                precondition(partial.units == units.prefix(6), "accepted a truncated picture")
            }
        }
        for broken in [Data(), Data([0, 0, 0, 0]), Data([255, 255, 255, 255, 1]), units + [0], units.dropLast()] {
            precondition(ViewPicture(broken, isKeyframe: false) == nil)
            precondition(ViewPicture(parameterSets: [], units: broken).encode() == nil)
        }
        precondition(ViewPicture(parameterSets: [Data([1])], units: units).encode() == nil)
        let length = UInt32(ViewPolicy.maximumPayloadBytes)
        let large = withUnsafeBytes(of: length.bigEndian) { Data($0) } + Data(count: Int(length))
        precondition(ViewPicture(parameterSets: [], units: large).encode() == nil)
        var generator = SystemRandomNumberGenerator()
        for _ in 0..<2_000 {
            let bytes = Data((0..<Int.random(in: 0...80, using: &generator)).map { _ in UInt8.random(in: 0...6, using: &generator) })
            if let parsed = ViewPicture(bytes, isKeyframe: Bool.random()) { precondition(parsed.encode() == bytes) }
            _ = ViewHeader(bytes)
        }
    }

    private static func checkMailbox() {
        let mailbox = ViewMailbox<Int>()
        precondition(!mailbox.canAccept && !mailbox.put(1) && mailbox.take() == nil)
        mailbox.open()
        // One scheduled delivery covers every image that arrives before it runs.
        precondition(mailbox.put(1) && !mailbox.put(2) && !mailbox.put(3))
        mailbox.beginDelivery()
        precondition(mailbox.dropped == 2 && mailbox.take() == 3 && mailbox.isEmpty)
        precondition(mailbox.put(4))
        mailbox.close()
        precondition(mailbox.take() == nil && !mailbox.put(5))
        mailbox.open()
        precondition(mailbox.dropped == 0)
        // The delivery scheduled before closing still runs once.
        precondition(!mailbox.put(6))
        mailbox.beginDelivery()
        precondition(mailbox.take() == 6)
    }

    // A viewer that decodes one picture every 100 ms against a 60 Hz camera. The
    // host must neither queue pictures for it nor show it an old shot at the end.
    private static func checkSlowViewer() {
        let mailbox = ViewMailbox<UInt64>()
        mailbox.open()
        var pacer = ViewPacer()
        var decoding: [(sequence: UInt64, image: UInt64)] = []
        var encoded = 0
        var last: UInt64 = 0
        func encode(_ now: UInt64) {
            while !mailbox.isEmpty, let slot = pacer.begin(now: now), let image = mailbox.take() {
                precondition(slot.isKeyframe == (slot.sequence == 1))
                decoding.append((slot.sequence, image))
                encoded += 1
                precondition(decoding.count <= ViewPolicy.window && pacer.inFlight == decoding.count)
            }
        }
        var now: UInt64 = 0
        for image in 1...UInt64(600) {
            now += 16_667
            if mailbox.put(image) { mailbox.beginDelivery() }
            encode(now)
            if image % 6 == 0 {
                let done = decoding.removeFirst()
                precondition(pacer.acknowledge(ViewReceipt(sequence: done.sequence)))
                // Three slots and one waiting image bound the age of every picture.
                precondition(image - done.image <= UInt64(6 * (ViewPolicy.window + 1)))
                last = done.image
                encode(now)
            }
        }
        precondition(encoded <= 100 + ViewPolicy.window)
        precondition(mailbox.dropped + UInt64(encoded) + (mailbox.isEmpty ? 0 : 1) == 600)
        // Motion stops. The final image still arrives.
        while !decoding.isEmpty {
            let done = decoding.removeFirst()
            precondition(pacer.acknowledge(ViewReceipt(sequence: done.sequence)))
            last = done.image
            encode(now)
        }
        precondition(last == 600 && pacer.inFlight == 0 && mailbox.isEmpty)

        // A viewer that stops acknowledging gets nothing more, then expires.
        pacer = ViewPacer()
        let first = pacer.begin(now: 1_000)
        precondition(first == ViewPacer.Slot(sequence: 1, isKeyframe: true))
        precondition(pacer.begin(now: 2_000)?.isKeyframe == false)
        precondition(!pacer.isStalled(now: 1_000 + ViewPolicy.stallUs - 1))
        precondition(pacer.isStalled(now: 1_000 + ViewPolicy.stallUs) && pacer.begin(now: 1_000 + ViewPolicy.stallUs) == nil)
        precondition(!pacer.hasExpired(now: 1_000 + ViewPolicy.stallUs) && pacer.hasExpired(now: 1_000 + ViewPolicy.expiryUs))
        precondition(!pacer.acknowledge(ViewReceipt(sequence: 3)))
        precondition(pacer.acknowledge(ViewReceipt(sequence: 1)) && !pacer.acknowledge(ViewReceipt(sequence: 1)))
        // Loss of the decoder, or of an encoded record, asks for a complete picture.
        precondition(pacer.acknowledge(ViewReceipt(sequence: 2, needsKeyframe: true)))
        precondition(pacer.begin(now: 700_000) == ViewPacer.Slot(sequence: 3, isKeyframe: true))
        pacer.abandon(3)
        precondition(pacer.inFlight == 0 && pacer.begin(now: 700_000) == ViewPacer.Slot(sequence: 4, isKeyframe: true))
    }

    private static func checkTrace() {
        var trace = ViewTrace()
        precondition(trace.summary.isEmpty)
        for index in 1...UInt64(4) {
            let capture = 1_000_000 + index * 20_000
            trace.send(makeHeader(index, captureUs: capture))
            // 35 ms of host work, 5 ms on the network, 6 ms decoding, 9 ms to the refresh.
            precondition(trace.show(.init(sequence: index, receivedUs: capture + 40_000, decodedUs: capture + 46_000,
                                          displayedUs: capture + 55_000)))
        }
        precondition(trace.motion.percentile(50) == 55_000 && trace.transport.percentile(95) == 5_000)
        precondition(trace.decode.percentile(50) == 6_000 && trace.display.percentile(50) == 9_000)
        precondition(abs(trace.framesPerSecond - 50) < 0.001)
        precondition(trace.summary.contains("p50/p95 55.0/55.0 ms (4) · 50 fps"))
        // Held shots, repeats and unknown pictures add no motion sample.
        trace.send(makeHeader(5))
        for sequence: UInt64 in [5, 5, 99] {
            precondition(trace.show(.init(sequence: sequence, receivedUs: 1, decodedUs: 2, displayedUs: 3)))
        }
        precondition(trace.motion.count == 4)
        trace.send(makeHeader(6, captureUs: 2_000_000))
        precondition(!trace.show(.init(sequence: 6, receivedUs: 3, decodedUs: 2, displayedUs: 4)))
        precondition(!trace.show(.init(sequence: 6, receivedUs: 1, decodedUs: 2, displayedUs: 3)))

        var window = LatencyWindow()
        precondition(window.percentile(50) == 0)
        for value in 1...UInt64(ViewPolicy.statisticsCapacity + 100) { window.add(value) }
        precondition(window.count == ViewPolicy.statisticsCapacity)
        precondition(window.percentile(50) == 250 && window.percentile(95) == 385)
    }

    private static func checkStaleness() {
        var receiver = ViewReceiver(generation: 9)
        precondition(receiver.status(now: 1) == .waiting)
        // A viewer can start only at a complete picture.
        precondition(receiver.receive(makeHeader(1)) == .skip)
        precondition(receiver.receive(makeHeader(2, captureUs: 1_000_000, isKeyframe: true)) == .decode)
        precondition(receiver.show(makeHeader(2, captureUs: 1_000_000), displayedUs: 1_060_000))
        precondition(receiver.status(now: 1_050_000) == .live && receiver.status(now: 1_559_999) == .live)
        precondition(receiver.status(now: 1_560_000) == .stalled)
        // Pictures queued during an outage keep the stalled mark. A current one clears it.
        precondition(receiver.receive(makeHeader(3, captureUs: 1_020_000)) == .decode)
        precondition(receiver.show(makeHeader(3, captureUs: 1_020_000), displayedUs: 3_000_000))
        precondition(receiver.status(now: 3_000_000) == .stalled)
        precondition(receiver.receive(makeHeader(4, captureUs: 2_950_000)) == .decode)
        precondition(receiver.show(makeHeader(4, captureUs: 2_950_000), displayedUs: 3_010_000))
        precondition(receiver.status(now: 3_010_000) == .live)
        precondition(!receiver.show(makeHeader(4, captureUs: 2_950_000), displayedUs: 3_020_000))
        // A held shot is paused rather than live, and has no age of its own.
        precondition(receiver.receive(makeHeader(5)) == .decode && receiver.show(makeHeader(5), displayedUs: 3_030_000))
        precondition(receiver.status(now: 3_030_000) == .paused)
        receiver.loseDecoder()
        precondition(receiver.receive(makeHeader(6)) == .skip)
        precondition(receiver.receive(makeHeader(7, isKeyframe: true)) == .decode)
        precondition(receiver.receive(makeHeader(7)) == .close)
        var other = makeHeader(8)
        other.generation = 10
        precondition(receiver.receive(other) == .close)
    }
}
