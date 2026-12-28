import AVFoundation
import Foundation
import UIKit

final class StreamController: ObservableObject {
    @Published var deviceName: String {
        didSet { beacon.setName(deviceName) }
    }
    @Published var streaming = false
    @Published var listenPort: UInt16 = 0
    @Published var clientCount = 0
    @Published var status = "Starting camera…"
    @Published var cameraReady = false

    let camera = CameraCapture()
    private let encoder = H264Encoder()
    private let server = TcpServer()
    private let beacon = DiscoveryBeacon()
    private let streamingFlag = NSLock()
    private var acceptingFrames = false

    init() {
        let initial = UIDevice.current.name
        deviceName = initial
        beacon.setName(initial)
        wire()
        boot()
    }

    deinit {
        setAcceptingFrames(false)
        beacon.stop()
        encoder.stop()
        server.stop()
        camera.stopRunning()
    }

    func toggleStreaming() {
        if streaming {
            stopStreaming()
        } else {
            startStreaming()
        }
    }

    private func wire() {
        camera.onFrame = { [weak self] sample in
            guard let self, self.isAcceptingFrames() else { return }
            self.encoder.encode(sample)
        }
        encoder.onConfiguration = { [weak self] record in
            self?.server.setExtradata(record, width: WireProtocol.width, height: WireProtocol.height, fps: WireProtocol.fps)
        }
        encoder.onAccessUnit = { [weak self] nal, keyframe, pts in
            self?.server.sendVideo(annexB: nal, keyframe: keyframe, ptsUs: pts)
        }
        encoder.onStatus = { [weak self] message in
            DispatchQueue.main.async { self?.status = message }
        }
        server.onPort = { [weak self] port in
            DispatchQueue.main.async {
                guard let self, self.streaming else { return }
                self.listenPort = port
                self.status = "Streaming on port \(port)."
                self.beacon.start(port: port)
            }
        }
        server.onClientCount = { [weak self] count in
            DispatchQueue.main.async { self?.clientCount = count }
        }
        server.onNeedKeyframe = { [weak self] in
            self?.encoder.requestKeyframe()
        }
        server.onFailure = { [weak self] message in
            DispatchQueue.main.async {
                guard let self, self.streaming else { return }
                self.stopStreaming()
                self.status = message
            }
        }
        beacon.onError = { [weak self] message in
            DispatchQueue.main.async {
                guard let self, self.streaming else { return }
                self.status = message
            }
        }
    }

    private func boot() {
        AVCaptureDevice.requestAccess(for: .video) { [weak self] granted in
            DispatchQueue.main.async {
                guard let self else { return }
                guard granted else {
                    self.status = "Camera permission denied."
                    return
                }
                do {
                    try self.camera.prepare()
                    self.camera.startRunning()
                    self.cameraReady = true
                    self.status = "Camera ready. 1920×1080 at 30 fps."
                } catch let error as CameraPipelineError {
                    self.status = error.description
                } catch {
                    self.status = error.localizedDescription
                }
            }
        }
    }

    private func startStreaming() {
        guard cameraReady, !streaming else { return }
        do {
            try encoder.start()
            try server.start()
            setAcceptingFrames(true)
            streaming = true
            status = "Waiting for a listen port…"
        } catch let error as CameraPipelineError {
            setAcceptingFrames(false)
            encoder.stop()
            server.stop()
            streaming = false
            status = error.description
        } catch {
            setAcceptingFrames(false)
            encoder.stop()
            server.stop()
            streaming = false
            status = error.localizedDescription
        }
    }

    private func stopStreaming() {
        setAcceptingFrames(false)
        beacon.stop()
        // Encoder first: once it stops it delivers nothing more, so server.stop() clears the last
        // of this session's parameter sets and none leak into the next one.
        encoder.stop()
        server.stop()
        streaming = false
        listenPort = 0
        clientCount = 0
        status = "Streaming stopped."
    }

    private func setAcceptingFrames(_ value: Bool) {
        streamingFlag.lock()
        acceptingFrames = value
        streamingFlag.unlock()
    }

    private func isAcceptingFrames() -> Bool {
        streamingFlag.lock()
        defer { streamingFlag.unlock() }
        return acceptingFrames
    }
}
