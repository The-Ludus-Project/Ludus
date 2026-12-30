import Foundation

// Synchronous GUI-thread snapshots only. The listener never holds a Qt object.
@_cdecl("LudusOpenPoseHost")
func openPoseHost(_ maxAge: UInt64) -> UnsafeMutableRawPointer {
    Unmanaged.passRetained(PoseHost(maximumAge: maxAge)).toOpaque()
}

@_cdecl("LudusClosePoseHost")
func closePoseHost(_ handle: UnsafeMutableRawPointer) {
    Unmanaged<PoseHost>.fromOpaque(handle).takeRetainedValue().end("Revoked.")
}

@_cdecl("LudusApprovePoseHost")
func approvePoseHost(_ handle: UnsafeMutableRawPointer) {
    Unmanaged<PoseHost>.fromOpaque(handle).takeUnretainedValue().approve()
}

@_cdecl("LudusMarkPoseHost")
func markPoseHost(_ handle: UnsafeMutableRawPointer) {
    Unmanaged<PoseHost>.fromOpaque(handle).takeUnretainedValue().calibrate()
}

typealias StatusSink = @convention(c) (UnsafeMutableRawPointer, UnsafePointer<CChar>, UInt16,
                                        Bool, Bool, UInt64, UInt64) -> Void
typealias PoseSink = @convention(c) (UnsafeMutableRawPointer, UInt64, UInt64, UInt64, UInt64, UInt64, UInt64,
                                     Float, Float, Float, Float, Float, Float, Float) -> Void

@_cdecl("LudusReadPoseHost")
func readPoseHost(_ handle: UnsafeMutableRawPointer, _ context: UnsafeMutableRawPointer, _ isExtraction: Bool,
                  _ status: StatusSink, _ pose: PoseSink) {
    let host = Unmanaged<PoseHost>.fromOpaque(handle).takeUnretainedValue()
    host.checkDeadline()
    let now = PosePolicy.now()
    host.expireSample(now: now)
    if isExtraction { host.measure(now: now) }
    let port = host.phase == .listening ? (host.port ?? 0) : 0
    let text = port == 0 ? host.message + host.statistics : host.key
    text.withCString {
        status(context, $0, port, host.phase == .approval, host.phase == .ended, host.holds, host.discarded)
    }
    if let value = host.pose {
        let p = value.measurement.position
        let q = value.measurement.rotation
        pose(context, now, host.generation, value.measurement.origin, value.sequence, value.captureUs,
             value.uncertaintyUs, p.x, p.y, p.z, q.x, q.y, q.z, q.w)
    }
}
