import Foundation
import Network

/// TCP server. Each accepted OBS client receives the same hello and annex-B access units.
final class TcpServer {
    var onPort: ((UInt16) -> Void)?
    var onClientCount: ((Int) -> Void)?
    var onNeedKeyframe: (() -> Void)?
    var onFailure: ((String) -> Void)?

    private struct Client {
        let connection: NWConnection
        var busy = false
        var helloSent = false
        var needKeyframe = true
    }

    private let queue = DispatchQueue(label: "iobs.tcp")
    private var listener: NWListener?
    private var clients: [UUID: Client] = [:]
    private var extradata: Data?
    private var width: UInt16 = WireProtocol.width
    private var height: UInt16 = WireProtocol.height
    private var fps: UInt16 = WireProtocol.fps

    func start() throws {
        let tcp = NWProtocolTCP.Options()
        tcp.noDelay = true
        tcp.enableKeepalive = true
        tcp.keepaliveIdle = 2
        let params = NWParameters(tls: nil, tcp: tcp)
        params.allowLocalEndpointReuse = true
        let listener: NWListener
        do {
            listener = try NWListener(using: params)
        } catch {
            throw CameraPipelineError.listener(error.localizedDescription)
        }
        listener.newConnectionHandler = { [weak self] connection in
            self?.accept(connection)
        }
        listener.stateUpdateHandler = { [weak self, weak listener] state in
            guard let self, let listener else { return }
            switch state {
            case .ready:
                let port = listener.port?.rawValue ?? 0
                DispatchQueue.main.async { self.onPort?(port) }
            case .failed(let error):
                DispatchQueue.main.async {
                    self.onFailure?("Listener failed: \(error.localizedDescription)")
                }
            default:
                break
            }
        }
        listener.start(queue: queue)
        self.listener = listener
    }

    func stop() {
        queue.sync {
            let bye = WireProtocol.byeFrame()
            for client in clients.values {
                client.connection.send(content: bye, completion: .contentProcessed { _ in
                    client.connection.cancel()
                })
            }
            clients.removeAll()
            listener?.cancel()
            listener = nil
            extradata = nil
        }
        DispatchQueue.main.async { self.onClientCount?(0) }
    }

    func setExtradata(_ data: Data, width: UInt16, height: UInt16, fps: UInt16) {
        queue.async {
            let changed = self.extradata != data
            self.extradata = data
            self.width = width
            self.height = height
            self.fps = fps
            if changed {
                for id in self.clients.keys {
                    if var client = self.clients[id] {
                        client.helloSent = false
                        self.clients[id] = client
                    }
                }
            }
            for id in self.clients.keys {
                self.sendHelloIfPossible(id)
            }
        }
    }

    func sendVideo(annexB: Data, keyframe: Bool, ptsUs: UInt64) {
        queue.async {
            guard self.extradata != nil else { return }
            // Drop late frames rather than queue: one in-flight send per client.
            // Slow clients set needKeyframe and wait for the next IDR.
            let packet = WireProtocol.videoFrame(ptsUs: ptsUs, keyframe: keyframe, nal: annexB)
            for id in Array(self.clients.keys) {
                guard var client = self.clients[id], client.helloSent else { continue }
                if client.busy {
                    client.needKeyframe = true
                    self.clients[id] = client
                    continue
                }
                if client.needKeyframe && !keyframe {
                    continue
                }
                client.busy = true
                client.needKeyframe = false
                self.clients[id] = client
                self.send(client.connection, packet) { [weak self] error in
                    guard let self else { return }
                    if error != nil {
                        self.drop(id)
                        return
                    }
                    if var current = self.clients[id] {
                        current.busy = false
                        self.clients[id] = current
                        // Extradata may have changed while this frame was in flight.
                        self.sendHelloIfPossible(id)
                    }
                }
            }
        }
    }

    private func accept(_ connection: NWConnection) {
        let id = UUID()
        connection.stateUpdateHandler = { [weak self] state in
            guard let self else { return }
            switch state {
            case .ready:
                self.clients[id] = Client(connection: connection)
                self.sendHelloIfPossible(id)
                self.reportCount()
                self.onNeedKeyframe?()
            case .failed, .cancelled:
                self.drop(id)
            default:
                break
            }
        }
        connection.start(queue: queue)
    }

    private func sendHelloIfPossible(_ id: UUID) {
        guard var client = clients[id], let extradata, !client.helloSent, !client.busy else { return }
        let hello = WireProtocol.helloFrame(width: width, height: height, fps: fps, extradata: extradata)
        // Hold busy through hello so video cannot race ahead of parameter sets on the wire.
        client.busy = true
        client.helloSent = true
        client.needKeyframe = true
        clients[id] = client
        send(client.connection, hello) { [weak self] error in
            guard let self else { return }
            if error != nil {
                self.drop(id)
                return
            }
            if var current = self.clients[id] {
                current.busy = false
                self.clients[id] = current
            }
        }
    }

    private func send(_ connection: NWConnection, _ data: Data, done: @escaping (NWError?) -> Void) {
        connection.send(content: data, completion: .contentProcessed { [weak self] error in
            self?.queue.async {
                _ = data
                done(error)
            }
        })
    }

    private func drop(_ id: UUID) {
        if let client = clients.removeValue(forKey: id) {
            client.connection.cancel()
            reportCount()
        }
    }

    private func reportCount() {
        let count = clients.count
        DispatchQueue.main.async { self.onClientCount?(count) }
    }
}
