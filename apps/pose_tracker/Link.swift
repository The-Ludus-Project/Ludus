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
    static let microseconds: UInt64 = 1_000_000

    static func now() -> UInt64 { DispatchTime.now().uptimeNanoseconds / 1000 }

    static func parameters(key: String) -> NWParameters? {
        guard key.utf8.count == 2 * keyBytes, key.allSatisfy({ $0.isHexDigit }) else { return nil }
        let tls = NWProtocolTLS.Options()
        let security = tls.securityProtocolOptions
        let secret = Array(key.lowercased().utf8).withUnsafeBytes { DispatchData(bytes: $0) }
        let identity = Array("ludus-pose-v1".utf8).withUnsafeBytes { DispatchData(bytes: $0) }
        sec_protocol_options_add_pre_shared_key(security, secret as __DispatchData, identity as __DispatchData)
        sec_protocol_options_set_min_tls_protocol_version(security, .TLSv12)
        sec_protocol_options_set_max_tls_protocol_version(security, .TLSv12)
        guard let suite = tls_ciphersuite_t(rawValue: UInt16(TLS_PSK_WITH_AES_128_GCM_SHA256)) else { return nil }
        sec_protocol_options_append_tls_ciphersuite(security, suite)
        let tcp = NWProtocolTCP.Options()
        tcp.noDelay = true
        let parameters = NWParameters(tls: tls, tcp: tcp)
        parameters.prohibitedInterfaceTypes = [.cellular]
        parameters.acceptLocalOnly = true
        return parameters
    }
}

struct PoseRequest: Codable, Equatable {
    var version = PosePolicy.version
    var camera = PosePolicy.camera
    var generation: UInt64
    var sequence: UInt64
    var sentUs: UInt64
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
}

final class PoseLink {
    let connection: NWConnection
    var onReady: () -> Void = {}
    var onEnd: () -> Void = {}
    private(set) var isClosed = false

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
            case .failed, .cancelled, .waiting: self.close()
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
        connection.send(content: data, completion: .contentProcessed { [weak self] error in
            if error != nil { self?.close() }
        })
    }

    private func read(_ count: Int, _ completion: @escaping (Data) -> Void) {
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
