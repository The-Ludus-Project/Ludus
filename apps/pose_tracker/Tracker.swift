import ARKit
import AVFoundation
import SwiftUI

// Thanks to Apple, ARWorldTrackingConfiguration and ARCamera.transform
// https://developer.apple.com/documentation/arkit/arcamera/transform
// Keep ARKit's right-handed, gravity-aligned physical camera basis. Screen
// rotation must never rotate the virtual lens. No image or map leaves ARKit.
final class Tracker: NSObject, ObservableObject, ARSessionDelegate {
    private let sender = PoseSender()
    private var session: ARSession?
    private var origin: UInt64 = 0
    private var latest: PoseMeasurement?
    private var permissionRequest: UUID?
    @Published private(set) var phase = PoseSender.Phase.stopped
    @Published private(set) var recipient = ""
    @Published private(set) var message = "Sharing stopped"
    @Published private(set) var guidance = ""
    @Published private(set) var needsSettings = false

    override init() {
        super.init()
        sender.sample = { [weak self] in self?.latest }
        sender.changed = { [weak self] in
            guard let self else { return }
            self.phase = self.sender.phase
            self.recipient = self.sender.recipient
            self.message = self.sender.message
            if self.phase == .stopped {
                self.permissionRequest = nil
                self.retireSession()
                self.guidance = ""
            }
        }
    }

    func pair(address: String, key: String) {
        guard ARWorldTrackingConfiguration.isSupported else {
            sender.stop("Use an iPad with AR world tracking.")
            return
        }
        needsSettings = false
        sender.pair(address: address, key: key)
    }

    func start() {
        guard phase == .approved, permissionRequest == nil else { return }
        let request = UUID()
        permissionRequest = request
        AVCaptureDevice.requestAccess(for: .video) { [weak self] granted in
            DispatchQueue.main.async {
                guard let self, self.permissionRequest == request, self.phase == .approved else { return }
                self.permissionRequest = nil
                self.needsSettings = !granted
                self.sender.start(hasPermission: granted)
                if self.phase == .sharing { self.reset() }
            }
        }
    }

    func stop() { sender.stop() }

    private func retireSession() {
        session?.delegate = nil
        session?.pause()
        session = nil
        latest = nil
    }

    func reset() {
        guard phase == .sharing else { return }
        retireSession()
        origin += 1
        guidance = "Move slowly in a well-lit area. Then calibrate or resume on the Mac."
        let next = ARSession()
        session = next
        next.delegateQueue = .main
        next.delegate = self
        let configuration = ARWorldTrackingConfiguration()
        configuration.worldAlignment = .gravity
        next.run(configuration, options: [.resetTracking, .removeExistingAnchors])
    }

    func session(_ session: ARSession, didUpdate frame: ARFrame) {
        guard session === self.session, phase == .sharing else { return }
        guard case .normal = frame.camera.trackingState else {
            if latest != nil {
                origin += 1
                latest = nil
                guidance = "Tracking held. Uncover the camera, move slowly, then resume on the Mac."
            }
            return
        }
        let transform = frame.camera.transform
        let position = transform.columns.3
        if latest == nil { guidance = "Tracking ready · Calibrate or resume on the Mac." }
        latest = PoseMeasurement(origin: origin,
                                 captureUs: UInt64(frame.timestamp * Double(PosePolicy.microseconds)),
                                 position: [position.x, position.y, position.z],
                                 rotation: simd_quatf(transform).vector)
    }

    func sessionWasInterrupted(_ session: ARSession) {
        if session === self.session { sender.stop("Camera interrupted. Pair again to resume.") }
    }

    func session(_ session: ARSession, didFailWithError error: Error) {
        if session === self.session { sender.stop("Tracking failed. Check camera access and pair again.") }
    }
}

// Thanks to Eva PenzeyMoog, Design for Safety, chapter 5, steps 4–5
// https://alistapart.com/article/design-for-safety-excerpt/
// Keep the recipient and a local exit visible together during sharing.
@main
struct TrackerApp: App {
    @Environment(\.scenePhase) private var activity
    @StateObject private var tracker = Tracker()
    @State private var address = ""
    @State private var key = ""

    var body: some Scene {
        WindowGroup {
            ScrollView {
                VStack(alignment: .leading, spacing: 22) {
                    Label("Ludus Virtual Camera", systemImage: "viewfinder").font(.title2)
                    Label(tracker.message, systemImage: tracker.phase == .sharing ? "antenna.radiowaves.left.and.right" : "circle")
                        .font(.largeTitle.bold())
                    if tracker.phase == .stopped {
                        Text("In the Mac World view, open Virtual Camera and choose Pair iPad. Use the same local network.")
                        TextField("Mac address:port", text: $address)
                            .keyboardType(.numbersAndPunctuation)
                        SecureField("One-use pairing key", text: $key)
                            .textInputAutocapitalization(.never)
                            .autocorrectionDisabled()
                        Button("Pair with Mac") {
                            tracker.pair(address: address, key: key)
                            key = ""
                        }.disabled(address.isEmpty || key.isEmpty)
                        if tracker.needsSettings {
                            Button("Open Settings") {
                                if let url = URL(string: UIApplication.openSettingsURLString) {
                                    UIApplication.shared.open(url)
                                }
                            }
                        }
                    } else {
                        Text(tracker.recipient).font(.title.monospacedDigit()).textSelection(.enabled)
                        if tracker.phase == .approved {
                            Button("Start sharing pose") { tracker.start() }
                        }
                        Button(role: .destructive) { tracker.stop() } label: {
                            Label(tracker.phase == .sharing ? "Stop sharing" : "Cancel pairing",
                                  systemImage: "stop.circle.fill").frame(maxWidth: .infinity)
                        }
                        if tracker.phase == .sharing {
                            Text(tracker.guidance)
                            Button("Reset tracking") { tracker.reset() }.buttonStyle(.bordered)
                        }
                    }
                    Divider()
                    Text("Only position, rotation and tracking timing are shared. Camera images stay on this iPad.")
                        .foregroundStyle(.secondary)
                }
                .textFieldStyle(.roundedBorder)
                .buttonStyle(.borderedProminent)
                .controlSize(.large)
                .font(.title3)
                .frame(maxWidth: 600)
                .padding(32)
            }
        }
        .onChange(of: activity) { _, state in
            if state == .background || (state == .inactive && tracker.phase == .sharing) {
                key = ""
                tracker.stop()
            }
        }
    }
}
