import AVFoundation
import CoreMedia
import CoreVideo
import Foundation

/// Back camera locked to 1920x1080 at 30 fps. No audio input is added.
final class CameraCapture: NSObject, AVCaptureVideoDataOutputSampleBufferDelegate {
    let session = AVCaptureSession()
    var onFrame: ((CMSampleBuffer) -> Void)?

    private let output = AVCaptureVideoDataOutput()
    private let queue = DispatchQueue(label: "iobs.camera")
    private var configured = false

    func prepare() throws {
        if configured {
            return
        }
        guard let device = AVCaptureDevice.default(.builtInWideAngleCamera, for: .video, position: .back) else {
            throw CameraPipelineError.noCamera
        }

        session.beginConfiguration()
        session.sessionPreset = .inputPriority
        session.usesApplicationAudioSession = false

        let input = try AVCaptureDeviceInput(device: device)
        guard session.canAddInput(input) else {
            session.commitConfiguration()
            throw CameraPipelineError.cannotAddInput
        }
        session.addInput(input)

        try device.lockForConfiguration()
        guard let format = Self.pickFormat(device) else {
            device.unlockForConfiguration()
            session.commitConfiguration()
            throw CameraPipelineError.no1080p30Format
        }
        device.activeFormat = format
        let frameDuration = CMTime(value: 1, timescale: 30)
        device.activeVideoMinFrameDuration = frameDuration
        device.activeVideoMaxFrameDuration = frameDuration
        device.unlockForConfiguration()

        output.alwaysDiscardsLateVideoFrames = true
        output.videoSettings = [
            kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange
        ]
        output.setSampleBufferDelegate(self, queue: queue)
        guard session.canAddOutput(output) else {
            session.commitConfiguration()
            throw CameraPipelineError.cannotAddOutput
        }
        session.addOutput(output)
        lockLandscape(output.connection(with: .video))
        session.commitConfiguration()
        configured = true
    }

    func startRunning() {
        queue.async { [weak self] in
            guard let self, !self.session.isRunning else { return }
            self.session.startRunning()
        }
    }

    func stopRunning() {
        queue.async { [weak self] in
            guard let self, self.session.isRunning else { return }
            self.session.stopRunning()
        }
    }

    func captureOutput(
        _ output: AVCaptureOutput,
        didOutput sampleBuffer: CMSampleBuffer,
        from connection: AVCaptureConnection
    ) {
        onFrame?(sampleBuffer)
    }

    private func lockLandscape(_ connection: AVCaptureConnection?) {
        guard let connection else { return }
        if #available(iOS 17.0, *) {
            let angle: CGFloat = 0
            if connection.isVideoRotationAngleSupported(angle) {
                connection.videoRotationAngle = angle
            }
        } else if connection.isVideoOrientationSupported {
            connection.videoOrientation = .landscapeRight
        }
    }

    private static func pickFormat(_ device: AVCaptureDevice) -> AVCaptureDevice.Format? {
        var fallback: AVCaptureDevice.Format?
        for format in device.formats {
            let dims = CMVideoFormatDescriptionGetDimensions(format.formatDescription)
            guard dims.width == 1920, dims.height == 1080 else { continue }
            let supports30 = format.videoSupportedFrameRateRanges.contains { range in
                range.minFrameRate <= 30 && range.maxFrameRate >= 30
            }
            guard supports30 else { continue }
            fallback = format
            let subtype = CMFormatDescriptionGetMediaSubType(format.formatDescription)
            if subtype == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange
                || subtype == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
            {
                return format
            }
        }
        return fallback
    }
}
