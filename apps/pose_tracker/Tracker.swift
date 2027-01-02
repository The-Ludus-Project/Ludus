import ARKit
import AVFoundation
import SwiftUI
import VisionKit

// Thanks to Apple, ARWorldTrackingConfiguration and ARCamera.transform
// https://developer.apple.com/documentation/arkit/arcamera/transform
// Keep ARKit's right-handed, gravity-aligned physical camera basis. Screen
// rotation must never rotate the virtual lens. No image or map leaves ARKit.
final class Tracker: NSObject, ObservableObject, ARSessionDelegate {
    private let sender = PoseSender(frameDriven: true)
    private var session: ARSession?
    private var origin: UInt64 = 0
    private var latest: PoseMeasurement?
    private var permissionRequest: UUID?
    @Published private(set) var phase = PoseSender.Phase.stopped
    @Published private(set) var recipient = ""
    @Published private(set) var message = "Sharing stopped"
    @Published private(set) var guidance = ""
    @Published private(set) var needsSettings = false
    @Published private(set) var picture = Viewfinder.State()
    let surface = PictureSurface()
    private let viewfinder = Viewfinder(queue: DispatchQueue(label: "org.ludus.viewfinder", qos: .userInteractive))

    override init() {
        super.init()
        viewfinder.onPicture = { [weak surface] in surface?.show($0, $1) }
        surface.shown = { [weak viewfinder] in viewfinder?.didShow($0, displayedUs: $1) }
        viewfinder.changed = { [weak self] state in
            DispatchQueue.main.async {
                guard let self, self.phase == .sharing else { return }
                self.picture = state
            }
        }
        sender.sample = { [weak self] in self?.latest }
        sender.changed = { [weak self] in
            guard let self else { return }
            self.phase = self.sender.phase
            self.recipient = self.sender.recipient
            self.message = self.sender.message
            if self.phase == .stopped {
                self.permissionRequest = nil
                self.retireSession()
                self.viewfinder.stop()
                self.picture = Viewfinder.State()
                self.guidance = ""
            }
        }
    }

    func pair(_ text: String) {
        guard phase == .stopped else { return }
        guard let offer = PairingOffer(text) else {
            sender.stop("That isn’t a Ludus pairing code. Scan the code in Virtual Camera on the Mac.")
            return
        }
        guard ARWorldTrackingConfiguration.isSupported else {
            sender.stop("Use an iPad with AR world tracking.")
            return
        }
        needsSettings = false
        sender.pair(offer)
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
                guard self.phase == .sharing else { return }
                self.reset()
                if let view = self.sender.view, let generation = self.sender.generation {
                    self.viewfinder.start(view, generation: generation)
                }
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
        guidance = "Finding the room · Point the rear camera at a well-lit surface and move slowly."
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
        defer { sender.frameReady() }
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
        if latest == nil { guidance = "Tracking ready · Follow the current step in Virtual Camera on the Mac." }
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

// The scanner is dismissed before ARKit can acquire the camera. Reading a
// code requests a connection only. No AR session exists until local Start.
private struct MacCodeScanner: UIViewControllerRepresentable {
    let complete: (String?) -> Void

    @MainActor
    final class Coordinator: NSObject, DataScannerViewControllerDelegate {
        var complete: ((String?) -> Void)?

        init(_ complete: @escaping (String?) -> Void) { self.complete = complete }

        func finish(_ scanner: DataScannerViewController, _ result: String?) {
            guard let callback = complete else { return }
            complete = nil
            scanner.stopScanning()
            callback(result)
        }

        func dataScanner(_ scanner: DataScannerViewController, didAdd items: [RecognizedItem],
                         allItems: [RecognizedItem]) {
            for case .barcode(let code) in items {
                if let text = code.payloadStringValue { finish(scanner, text); return }
            }
        }

        func dataScanner(_ scanner: DataScannerViewController,
                         becameUnavailableWithError error: DataScannerViewController.ScanningUnavailable) {
            finish(scanner, nil)
        }
    }

    func makeCoordinator() -> Coordinator { Coordinator(complete) }

    func makeUIViewController(context: Context) -> DataScannerViewController {
        let scanner = DataScannerViewController(recognizedDataTypes: [.barcode(symbologies: [.qr])],
                                                isHighlightingEnabled: true)
        scanner.delegate = context.coordinator
        return scanner
    }

    func updateUIViewController(_ scanner: DataScannerViewController, context: Context) {
        let coordinator = context.coordinator
        Task { @MainActor in
            guard coordinator.complete != nil, !scanner.isScanning else { return }
            do { try scanner.startScanning() } catch { coordinator.finish(scanner, nil) }
        }
    }

    static func dismantleUIViewController(_ scanner: DataScannerViewController, coordinator: Coordinator) {
        coordinator.complete = nil
        scanner.stopScanning()
    }
}

// The layer keeps the camera's own aspect. Rotating the iPad changes the
// layout around the picture, never the shot.
private struct PictureView: UIViewRepresentable {
    let surface: PictureSurface

    final class Container: UIView {
        var picture: CALayer?

        override func layoutSubviews() {
            super.layoutSubviews()
            CATransaction.begin()
            CATransaction.setDisableActions(true)
            picture?.frame = bounds
            CATransaction.commit()
        }
    }

    func makeUIView(context: Context) -> Container {
        let view = Container()
        view.picture = surface.layer
        view.layer.addSublayer(surface.layer)
        return view
    }

    func updateUIView(_ view: Container, context: Context) {}
}

// Thanks to Eva PenzeyMoog, Design for Safety, chapter 5, steps 4–5
// https://alistapart.com/article/design-for-safety-excerpt/
// Keep the recipient and a local exit visible together during sharing.
@main
struct TrackerApp: App {
    @Environment(\.scenePhase) private var activity
    @StateObject private var tracker = Tracker()
    @State private var isScanning = false
    @State private var scanError: String?
    @State private var cameraRequest: UUID?

    private func scan() {
        let request = UUID()
        cameraRequest = request
        AVCaptureDevice.requestAccess(for: .video) { allowed in
            DispatchQueue.main.async {
                guard cameraRequest == request, tracker.phase == .stopped else { return }
                cameraRequest = nil
                guard allowed else {
                    scanError = "Allow Camera in Settings to scan a code. You can also paste the code from the Mac."
                    return
                }
                guard DataScannerViewController.isSupported, DataScannerViewController.isAvailable else {
                    scanError = "Scanner unavailable. Choose Copy code on the Mac, then tap Paste here."
                    return
                }
                scanError = nil
                isScanning = true
            }
        }
    }

    private var connect: some View {
        VStack(alignment: .leading, spacing: 20) {
            Text("Connect to a Mac").font(.largeTitle.bold())
            Text("In the Mac World view, choose **View → Virtual Camera → Pair iPad**. Keep Wi-Fi and Bluetooth on.")
            if let problem = scanError ?? (tracker.message == "Sharing stopped" ? nil : tracker.message) {
                Label(problem, systemImage: "exclamationmark.triangle.fill")
                    .foregroundStyle(.primary)
                    .padding().frame(maxWidth: .infinity, alignment: .leading)
                    .background(.orange.opacity(0.14), in: RoundedRectangle(cornerRadius: 14))
            }
            Button(action: scan) {
                Label("Scan Mac code", systemImage: "qrcode.viewfinder").frame(maxWidth: .infinity)
            }
            .buttonStyle(.borderedProminent)
            .disabled(cameraRequest != nil)
            HStack {
                PasteButton(payloadType: String.self) { values in
                    guard let value = values.first else { return }
                    scanError = nil
                    tracker.pair(value)
                }
                Text("Or use Copy code on the Mac and paste it here.")
                    .font(.body).foregroundStyle(.secondary)
            }
            if tracker.needsSettings || scanError != nil || tracker.message.contains("Local Network") {
                Button("Open Settings") {
                    if let url = URL(string: UIApplication.openSettingsURLString) {
                        UIApplication.shared.open(url)
                    }
                }
            }
        }
    }

    private var session: some View {
        VStack(alignment: .leading, spacing: 18) {
            Text(tracker.message).font(.largeTitle.bold())
            Label(tracker.recipient, systemImage: "desktopcomputer")
                .font(.title2.monospacedDigit()).textSelection(.enabled)
            if tracker.phase == .pairing {
                HStack {
                    ProgressView()
                    Text("No motion is being sent.")
                }
            }
            if tracker.phase == .approved {
                Text("Check the Mac and camera above. Sharing starts only when you tap below. " +
                     "The Mac can then show you its picture of the shot.")
                Button("Start sharing pose") { tracker.start() }
                    .buttonStyle(.borderedProminent)
            }
            Button(role: .destructive) { tracker.stop() } label: {
                Label("Cancel pairing", systemImage: "stop.circle.fill").frame(maxWidth: .infinity)
            }
            .buttonStyle(.borderedProminent)
        }
    }

    @ViewBuilder private var pictureLabel: some View {
        switch tracker.picture.status {
        case .live: Label("Live", systemImage: "antenna.radiowaves.left.and.right").foregroundStyle(.green)
        case .paused: Label("Shot paused", systemImage: "pause.circle.fill").foregroundStyle(.orange)
        case .stalled: Label("Picture stalled", systemImage: "exclamationmark.triangle.fill").foregroundStyle(.orange)
        case .waiting: Label("No picture yet", systemImage: "hourglass").foregroundStyle(.secondary)
        }
    }

    // No scrolling here: the recipient and Stop stay on screen in every
    // orientation, and the picture takes the remaining space.
    private var viewfinder: some View {
        VStack(spacing: 12) {
            HStack {
                Label(tracker.recipient, systemImage: "desktopcomputer").monospacedDigit()
                Spacer()
                pictureLabel
            }.font(.headline)
            ZStack {
                Color.black
                PictureView(surface: tracker.surface).opacity(tracker.picture.status == .waiting ? 0 : 1)
                if tracker.picture.status != .live {
                    Text(tracker.picture.message)
                        .foregroundStyle(.white)
                        .multilineTextAlignment(.center)
                        .padding().background(.black.opacity(0.7), in: RoundedRectangle(cornerRadius: 14))
                        .padding()
                }
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            Text(tracker.picture.detail).font(.footnote.monospacedDigit()).foregroundStyle(.secondary).lineLimit(1)
            Text(tracker.guidance).font(.body).lineLimit(3).minimumScaleFactor(0.7)
            HStack {
                Button(role: .destructive) { tracker.stop() } label: {
                    Label("Stop sharing", systemImage: "stop.circle.fill").frame(maxWidth: .infinity)
                }
                .buttonStyle(.borderedProminent)
                Button("Reset tracking") { tracker.reset() }.buttonStyle(.bordered)
            }
            .layoutPriority(1)
            privacy.font(.footnote)
        }
        .controlSize(.large)
        .padding()
    }

    private var privacy: some View {
        Label("Only position, rotation and timing are shared. Camera images stay on this iPad.",
              systemImage: "lock.fill").foregroundStyle(.secondary)
    }

    private var pairing: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 24) {
                HStack {
                    Label("Ludus Virtual Camera", systemImage: "viewfinder")
                    Spacer()
                    if tracker.phase == .stopped { Text("Sharing stopped").foregroundStyle(.secondary) }
                }.font(.headline)
                Divider()
                if tracker.phase == .stopped { connect } else { session }
                Divider()
                privacy.font(.body)
            }
            .controlSize(.large)
            .font(.title3)
            .frame(maxWidth: 560)
            .padding(32)
        }
    }

    var body: some Scene {
        WindowGroup {
            Group {
                if tracker.phase == .sharing { viewfinder } else { pairing }
            }
            .sheet(isPresented: $isScanning) {
                NavigationStack {
                    MacCodeScanner { result in
                        guard isScanning else { return }
                        isScanning = false
                        if let result { tracker.pair(result) }
                        else { scanError = "Scanner interrupted. Scan again or paste the code from the Mac." }
                    }
                    .navigationTitle("Scan the code in Virtual Camera")
                    .navigationBarTitleDisplayMode(.inline)
                    .toolbar {
                        ToolbarItem(placement: .cancellationAction) {
                            Button("Cancel") { isScanning = false }
                        }
                    }
                }
            }
        }
        .onChange(of: tracker.phase) { _, phase in
            // Framing a shot needs no touches. Auto-Lock would end it.
            UIApplication.shared.isIdleTimerDisabled = phase == .sharing
        }
        .onChange(of: activity) { _, state in
            if state == .background || (state == .inactive && tracker.phase == .sharing) {
                cameraRequest = nil
                isScanning = false
                tracker.stop()
            }
        }
    }
}
