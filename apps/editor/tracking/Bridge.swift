import Foundation

// Timestamp replies away from the Qt/Metal presentation loop. Only bounded
// state changes and snapshots run on this queue. No synchronous socket I/O
// or callbacks to the GUI. A revoked host cannot publish another snapshot.
private let hostQueue = DispatchQueue(label: "org.ludus.pose-host", qos: .userInitiated)
@_cdecl("LudusOpenPoseHost")
func openPoseHost(_ maxAge: UInt64) -> UnsafeMutableRawPointer {
    hostQueue.sync {
        Unmanaged.passRetained(PoseHost(maximumAge: maxAge, queue: hostQueue)).toOpaque()
    }
}

@_cdecl("LudusClosePoseHost")
func closePoseHost(_ handle: UnsafeMutableRawPointer) {
    hostQueue.sync { Unmanaged<PoseHost>.fromOpaque(handle).takeRetainedValue().end("Revoked.") }
}

@_cdecl("LudusApprovePoseHost")
func approvePoseHost(_ handle: UnsafeMutableRawPointer) {
    hostQueue.sync { Unmanaged<PoseHost>.fromOpaque(handle).takeUnretainedValue().approve() }
}

@_cdecl("LudusMarkPoseHost")
func markPoseHost(_ handle: UnsafeMutableRawPointer) {
    hostQueue.sync { Unmanaged<PoseHost>.fromOpaque(handle).takeUnretainedValue().calibrate() }
}

typealias StatusSink = @convention(c) (UnsafeMutableRawPointer, UnsafePointer<CChar>, UInt16,
                                        Bool, Bool, UInt64, UInt64, UInt64) -> Void
typealias PoseSink = @convention(c) (UnsafeMutableRawPointer, UInt64, UInt64, UInt64, UInt64, UInt64, UInt64,
                                     Float, Float, Float, Float, Float, Float, Float) -> Void

@_cdecl("LudusReadPoseHost")
func readPoseHost(_ handle: UnsafeMutableRawPointer, _ context: UnsafeMutableRawPointer, _ isExtraction: Bool,
                  _ status: StatusSink, _ pose: PoseSink) {
    let (text, port, canApprove, hasEnded, holds, discarded, remaining, now, generation, latest) = hostQueue.sync {
        let host = Unmanaged<PoseHost>.fromOpaque(handle).takeUnretainedValue()
        host.checkDeadline()
        let now = PosePolicy.now()
        host.expireSample(now: now)
        if isExtraction { host.measure(now: now) }
        let port = host.phase == .listening ? (host.port ?? 0) : 0
        let text = port == 0 ? host.message + host.statistics : host.offer.text
        return (text, port, host.phase == .approval, host.phase == .ended, host.holds,
                host.discarded, host.secondsRemaining, now, host.generation, host.readPose())
    }
    text.withCString { status(context, $0, port, canApprove, hasEnded, holds, discarded, remaining) }
    if let value = latest {
        let p = value.measurement.position
        let q = value.measurement.rotation
        pose(context, now, generation, value.measurement.origin, value.sequence, value.captureUs,
             value.uncertaintyUs, p.x, p.y, p.z, q.x, q.y, q.z, q.w)
    }
}
