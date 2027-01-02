import CryptoKit
import Foundation
import Network
import Security
import simd

// Each endpoint owns one serial queue. One request permits one replaceable sample.
// The version fixes the role (pose only), framing, units and component order.
enum PosePolicy {
    static let version = 1
    static let camera = "Session Camera"
    static let keyBytes = 16
    static let maximumBytes = 768
    static let pairingSeconds: UInt64 = 120
    static let idleSeconds: UInt64 = 3
    static let maximumUncertaintyUs: UInt64 = 25_000
    static let pollMilliseconds = 16
    static let frameWaitUs: UInt64 = 25_000
    static let minimumRequestUs: UInt64 = 8_000
    static let microseconds: UInt64 = 1_000_000

    static func now() -> UInt64 { DispatchTime.now().uptimeNanoseconds / 1000 }

    static func isValidKey(_ key: String) -> Bool {
        key.utf8.count == 2 * keyBytes && key.allSatisfy { $0.isASCII && $0.isHexDigit }
    }

    static func parameters(key: String, identity: String = "ludus-pose-v1") -> NWParameters? {
        guard isValidKey(key) else { return nil }
        let tls = NWProtocolTLS.Options()
        let security = tls.securityProtocolOptions
        let secret = Array(key.lowercased().utf8).withUnsafeBytes { DispatchData(bytes: $0) }
        let name = Array(identity.utf8).withUnsafeBytes { DispatchData(bytes: $0) }
        sec_protocol_options_add_pre_shared_key(security, secret as __DispatchData, name as __DispatchData)
        sec_protocol_options_set_min_tls_protocol_version(security, .TLSv12)
        sec_protocol_options_set_max_tls_protocol_version(security, .TLSv12)
        guard let suite = tls_ciphersuite_t(rawValue: UInt16(TLS_PSK_WITH_AES_128_GCM_SHA256)) else { return nil }
        sec_protocol_options_append_tls_ciphersuite(security, suite)
        let tcp = NWProtocolTCP.Options()
        tcp.noDelay = true
        let parameters = NWParameters(tls: tls, tcp: tcp)
        parameters.prohibitedInterfaceTypes = [.cellular]
        parameters.acceptLocalOnly = true
        parameters.includePeerToPeer = true
        return parameters
    }
}

// QR and explicit paste carry the same single-use offer. No URL handler,
// external host, camera command or authorization to start tracking is implied.
struct PairingOffer {
    static let prefix = "ludus-pose-v1"
    static let serviceType = "_ludus-pose._tcp"
    let identifier: UUID
    let key: String

    var serviceName: String { "Ludus-" + identifier.uuidString }
    var recipient: String { "Mac " + identifier.uuidString.prefix(6) }
    var endpoint: NWEndpoint {
        .service(name: serviceName, type: Self.serviceType, domain: "local.", interface: nil)
    }
    var text: String { "\(Self.prefix)|\(identifier.uuidString)|\(key)" }

    init(identifier: UUID, key: String) {
        self.identifier = identifier
        self.key = key
    }

    init?(_ payload: String) {
        guard payload.utf8.count <= PosePolicy.maximumBytes else { return nil }
        let parts = payload.trimmingCharacters(in: .whitespacesAndNewlines)
            .split(separator: "|", omittingEmptySubsequences: false)
        guard parts.count == 3, parts[0] == Self.prefix,
              let identifier = UUID(uuidString: String(parts[1])),
              PosePolicy.isValidKey(String(parts[2])) else { return nil }
        self.init(identifier: identifier, key: String(parts[2]))
    }
}

// The paired iPad may also watch the camera it drives. Deriving a separate key
// keeps that grant apart from the pose grant: holding it opens the picture
// only, and the host can withdraw it while tracking continues.
struct ViewOffer {
    static let serviceType = "_ludus-view._tcp"
    static let identity = "ludus-view-v1"
    let identifier: UUID
    let key: String

    var serviceName: String { "Ludus-View-" + identifier.uuidString }
    var endpoint: NWEndpoint {
        .service(name: serviceName, type: Self.serviceType, domain: "local.", interface: nil)
    }
}

extension PairingOffer {
    var view: ViewOffer {
        let secret = HKDF<SHA256>.deriveKey(inputKeyMaterial: SymmetricKey(data: Data(key.lowercased().utf8)),
                                            info: Data(ViewOffer.identity.utf8), outputByteCount: PosePolicy.keyBytes)
        return ViewOffer(identifier: identifier, key: secret.withUnsafeBytes { bytes in
            bytes.map { String(format: "%02x", $0) }.joined()
        })
    }
}

struct PoseRequest: Codable, Equatable {
    var version = PosePolicy.version
    var camera = PosePolicy.camera
    var generation: UInt64
    var sequence: UInt64
    var sentUs: UInt64
    // Only present after both peers have opted in to frame-paced replies.
    var waitForFrame: Bool?
}

struct PoseMeasurement: Codable {
    var origin: UInt64
    var captureUs: UInt64
    var position: SIMD3<Float>
    var rotation: SIMD4<Float>

    var isValid: Bool {
        origin > 0 && captureUs > 0 && simd_reduce_max(abs(position)) <= 10_000 &&
            position.x.isFinite && position.y.isFinite && position.z.isFinite &&
            abs(simd_length_squared(rotation) - 1) <= 0.0001
    }
}

struct PoseReply: Codable {
    var request: PoseRequest
    var deviceUs: UInt64
    // Absence reports loss or limited tracking, never a synthetic identity pose.
    var measurement: PoseMeasurement?
    // Zero on the local Start acknowledgement advertises frame pacing.
    // Legacy peers omit this field and continue polling at the old cadence.
    var waitedUs: UInt64?
}

final class PoseLink {
    let connection: NWConnection
    var onReady: () -> Void = {}
    var onEnd: () -> Void = {}
    private(set) var isClosed = false
    private(set) var failure: NWError?

    init(_ connection: NWConnection) { self.connection = connection }

    func start(on queue: DispatchQueue = .main) {
        connection.stateUpdateHandler = { [weak self] state in
            guard let self, !self.isClosed else { return }
            switch state {
            case .ready:
                guard let tls = self.connection.metadata(definition: NWProtocolTLS.definition) as? NWProtocolTLS.Metadata,
                      sec_protocol_metadata_get_negotiated_tls_ciphersuite(tls.securityProtocolMetadata).rawValue ==
                        UInt16(TLS_PSK_WITH_AES_128_GCM_SHA256) else { self.close(); return }
                self.onReady()
            case .failed(let error), .waiting(let error):
                self.failure = error
                self.close()
            case .cancelled: self.close()
            default: break
            }
        }
        connection.start(queue: queue)
    }

    func close() {
        guard !isClosed else { return }
        isClosed = true
        connection.forceCancel()
        onEnd()
    }

    func send<T: Encodable>(_ packet: T) {
        guard !isClosed, let body = try? JSONEncoder().encode(packet),
              body.count <= PosePolicy.maximumBytes else { close(); return }
        var data = withUnsafeBytes(of: UInt16(body.count).littleEndian) { Data($0) }
        data.append(body)
        sendBytes(data)
    }

    func sendBytes(_ data: Data) {
        guard !isClosed else { return }
        connection.send(content: data, completion: .contentProcessed { [weak self] error in
            if error != nil { self?.close() }
        })
    }

    func read(_ count: Int, _ completion: @escaping (Data) -> Void) {
        guard !isClosed else { return }
        connection.receive(minimumIncompleteLength: count, maximumLength: count) { [weak self] data, _, _, error in
            guard let self, !self.isClosed else { return }
            guard error == nil, let data, data.count == count else { self.close(); return }
            completion(data)
        }
    }

    func receive<T: Decodable>(_ type: T.Type, _ completion: @escaping (T) -> Void) {
        read(MemoryLayout<UInt16>.size) { [weak self] header in
            let count = header.withUnsafeBytes { Int(UInt16(littleEndian: $0.loadUnaligned(as: UInt16.self))) }
            guard count > 0, count <= PosePolicy.maximumBytes else { self?.close(); return }
            self?.read(count) { [weak self] data in
                guard let packet = try? JSONDecoder().decode(type, from: data) else { self?.close(); return }
                completion(packet)
            }
        }
    }
}
