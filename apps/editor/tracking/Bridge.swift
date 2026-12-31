import Foundation

// Timestamp replies away from the Qt/Metal presentation loop. Only bounded
// state changes and snapshots run on this queue. No synchronous socket I/O
// or widget access. A revoked host cannot publish another snapshot.
private let hostQueue = DispatchQueue(label: "org.ludus.pose-host", qos: .userInitiated)
@_cdecl("LudusOpenPoseHost")
func openPoseHost(_ maxAge: UInt64) -> UnsafeMutableRawPointer {
    hostQueue.sync {
        Unmanaged.passRetained(PoseHost(maximumAge: maxAge, queue: hostQueue)).toOpaque()
    }
}

typealias PoseWake = @convention(c) (UnsafeMutableRawPointer) -> Void

// The callback only posts a Qt event. Synchronous close on the same serial
// queue retires it before the receiving widget can be destroyed.
@_cdecl("LudusArmPoseHost")
func armPoseHost(_ handle: UnsafeMutableRawPointer, _ context: UnsafeMutableRawPointer, _ wake: @escaping PoseWake) {
    hostQueue.sync {
        let host = Unmanaged<PoseHost>.fromOpaque(handle).takeUnretainedValue()
        if host.phase == .sharing { host.wakeConsumer = { wake(context) } }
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

@_cdecl("LudusPublishPoseHost")
func publishPoseHost(_ handle: UnsafeMutableRawPointer) {
    hostQueue.sync { Unmanaged<PoseHost>.fromOpaque(handle).takeUnretainedValue().guide.publish() }
}

@_cdecl("LudusBeginPoseCheck")
func beginPoseCheck(_ handle: UnsafeMutableRawPointer, _ travel: Bool) {
    hostQueue.sync {
        let host = Unmanaged<PoseHost>.fromOpaque(handle).takeUnretainedValue()
        guard host.phase == .sharing, host.pose != nil else { return }
        if travel { host.guide.beginTravel() } else { host.guide.beginMovement() }
    }
}

@_cdecl("LudusSetPoseMark")
func setPoseMark(_ handle: UnsafeMutableRawPointer) {
    hostQueue.sync {
        let host = Unmanaged<PoseHost>.fromOpaque(handle).takeUnretainedValue()
        host.expireSample(now: PosePolicy.now())
        if let pose = host.pose { host.guide.setMark(pose.measurement) }
    }
}

@_cdecl("LudusEndPoseCheck")
func endPoseCheck(_ handle: UnsafeMutableRawPointer) {
    hostQueue.sync { Unmanaged<PoseHost>.fromOpaque(handle).takeUnretainedValue().guide = MotionGuide() }
}

typealias StatusSink = @convention(c) (UnsafeMutableRawPointer, UnsafePointer<CChar>, UInt16,
                                        Bool, Bool, UInt64, UInt64, UInt64, UnsafePointer<CChar>, Bool) -> Void
typealias PoseSink = @convention(c) (UnsafeMutableRawPointer, UInt64, UInt64, UInt64, UInt64, UInt64, UInt64,
                                     Float, Float, Float, Float, Float, Float, Float) -> Void

@_cdecl("LudusReadPoseHost")
func readPoseHost(_ handle: UnsafeMutableRawPointer, _ context: UnsafeMutableRawPointer, _ isExtraction: Bool,
                  _ status: StatusSink, _ pose: PoseSink) {
    let (text, port, canApprove, hasEnded, holds, discarded, remaining, now, generation, latest, guide) = hostQueue.sync {
        let host = Unmanaged<PoseHost>.fromOpaque(handle).takeUnretainedValue()
        host.checkDeadline()
        let now = PosePolicy.now()
        host.expireSample(now: now)
        if isExtraction { host.measure(now: now) }
        let port = host.phase == .listening ? (host.port ?? 0) : 0
        let text = port == 0 ? host.message + (host.pose == nil ? "" : host.statistics) : host.offer.text
        return (text, port, host.phase == .approval, host.phase == .ended, host.holds,
                host.discarded, host.secondsRemaining, now, host.generation, host.readPose(), host.guide)
    }
    text.withCString { message in
        guide.prompt.withCString { prompt in
            status(context, message, port, canApprove, hasEnded, holds, discarded, remaining,
                   prompt, guide.step == .setup)
        }
    }
    if let value = latest {
        let p = value.measurement.position
        let q = value.measurement.rotation
        pose(context, now, generation, value.measurement.origin, value.sequence, value.captureUs,
             value.uncertaintyUs, p.x, p.y, p.z, q.x, q.y, q.z, q.w)
    }
}
