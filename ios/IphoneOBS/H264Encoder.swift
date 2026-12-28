import AVFoundation
import CoreMedia
import CoreVideo
import Foundation
import VideoToolbox

/// Real-time Baseline H.264. No B-frames. Annex-B access units, keyframe about every 1s, ~6 Mbps.
///
/// `stop()` never waits for the encoder, so it is safe on the main thread. Each start gets its own
/// `Session`, and output from a session that is no longer `current` is discarded.
final class H264Encoder {
    /// Called with `lock` held so that nothing is delivered after `stop()` returns.
    /// Handlers must only hand the data off. They must not block or call back into the encoder.
    var onConfiguration: ((Data) -> Void)?
    var onAccessUnit: ((Data, Bool, UInt64) -> Void)?
    var onStatus: ((String) -> Void)?

    fileprivate final class Session {
        weak var owner: H264Encoder?
        var compression: VTCompressionSession?
        /// Serializes frame submission with teardown, so no frame reaches an invalidated session.
        let queue = DispatchQueue(label: "iobs.encoder")
        /// Used only by the output callback, which VideoToolbox runs one frame at a time.
        var sps = Data()
        var pps = Data()
        var record: Data?

        init(owner: H264Encoder) {
            self.owner = owner
        }
    }

    /// Guards the three properties below and delivery. Never held across a VideoToolbox call: the
    /// output callback takes it, and VideoToolbox can wait for that callback.
    private let lock = NSLock()
    private var current: Session?
    private var forceKeyframe = false
    private var warnedSize = false
    private let width: Int32
    private let height: Int32
    private let fps: Int32

    init(width: Int32 = 1920, height: Int32 = 1080, fps: Int32 = 30) {
        self.width = width
        self.height = height
        self.fps = fps
    }

    func start() throws {
        stop()
        let session = Session(owner: self)
        var created: VTCompressionSession?
        let status = VTCompressionSessionCreate(
            allocator: kCFAllocatorDefault,
            width: width,
            height: height,
            codecType: kCMVideoCodecType_H264,
            encoderSpecification: nil,
            imageBufferAttributes: nil,
            compressedDataAllocator: nil,
            outputCallback: h264OutputCallback,
            refcon: Unmanaged.passUnretained(session).toOpaque(),
            compressionSessionOut: &created
        )
        guard status == noErr, let created else {
            throw CameraPipelineError.encoder(status)
        }
        do {
            try configure(created)
        } catch {
            VTCompressionSessionInvalidate(created)
            throw error
        }
        let prepared = VTCompressionSessionPrepareToEncodeFrames(created)
        guard prepared == noErr else {
            VTCompressionSessionInvalidate(created)
            throw CameraPipelineError.encoder(prepared)
        }
        session.compression = created
        lock.lock()
        current = session
        forceKeyframe = false
        warnedSize = false
        lock.unlock()
    }

    /// Detaches the session and returns. Pending frames drain on the session's own queue.
    func stop() {
        lock.lock()
        let detached = current
        current = nil
        forceKeyframe = false
        lock.unlock()
        guard let old = detached, let compression = old.compression else { return }
        old.queue.async {
            // The callback's refcon is unretained, so `old` must outlive the invalidate.
            withExtendedLifetime(old) {
                VTCompressionSessionCompleteFrames(compression, untilPresentationTimeStamp: .invalid)
                VTCompressionSessionInvalidate(compression)
            }
        }
    }

    deinit {
        stop()
    }

    func requestKeyframe() {
        lock.lock()
        forceKeyframe = true
        lock.unlock()
    }

    func encode(_ sampleBuffer: CMSampleBuffer) {
        guard let image = CMSampleBufferGetImageBuffer(sampleBuffer) else { return }
        lock.lock()
        let candidate = current
        lock.unlock()
        guard let active = candidate, let compression = active.compression else { return }

        let bufferWidth = CVPixelBufferGetWidth(image)
        let bufferHeight = CVPixelBufferGetHeight(image)
        if bufferWidth != Int(width) || bufferHeight != Int(height) {
            lock.lock()
            let shouldWarn = !warnedSize
            warnedSize = true
            lock.unlock()
            if shouldWarn {
                onStatus?("Camera delivered \(bufferWidth)×\(bufferHeight), expected \(width)×\(height).")
            }
            return
        }
        let pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer)
        guard pts.isValid else { return }

        active.queue.sync {
            // If stop() runs after this check, its teardown is queued behind this block.
            lock.lock()
            guard current === active else {
                lock.unlock()
                return
            }
            let force = forceKeyframe
            forceKeyframe = false
            lock.unlock()

            var info = VTEncodeInfoFlags()
            var properties: CFDictionary?
            if force {
                properties = [kVTEncodeFrameOptionKey_ForceKeyFrame: true] as CFDictionary
            }
            VTCompressionSessionEncodeFrame(
                compression,
                imageBuffer: image,
                presentationTimeStamp: pts,
                duration: CMTime(value: 1, timescale: fps),
                frameProperties: properties,
                sourceFrameRefcon: nil,
                infoFlagsOut: &info
            )
        }
    }

    fileprivate func handleEncoded(_ sampleBuffer: CMSampleBuffer, from session: Session) {
        let key = Self.isKeyframe(sampleBuffer)
        if let sets = Self.parameterSets(sampleBuffer) {
            session.sps = sets.sps
            session.pps = sets.pps
            if let record = WireProtocol.avcDecoderConfigurationRecord(sps: sets.sps, pps: sets.pps),
               session.record != record
            {
                session.record = record
                deliver(from: session) { onConfiguration?(record) }
            }
        }
        guard let accessUnit = Self.annexB(sampleBuffer, keyframe: key, sps: session.sps, pps: session.pps) else {
            return
        }
        let pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer)
        guard pts.isValid else { return }
        let microsTime = CMTimeConvertScale(pts, timescale: 1_000_000, method: .default)
        guard microsTime.isValid, microsTime.value >= 0 else { return }
        let micros = UInt64(microsTime.value)
        deliver(from: session) { onAccessUnit?(accessUnit, key, micros) }
    }

    private func deliver(from session: Session, _ body: () -> Void) {
        lock.lock()
        defer { lock.unlock() }
        guard current === session else { return }
        body()
    }

    private func configure(_ session: VTCompressionSession) throws {
        try setBool(session, kVTCompressionPropertyKey_RealTime, true)
        try setBool(session, kVTCompressionPropertyKey_AllowFrameReordering, false)
        // Zero-frame delay when supported; some encoders reject 0 and keep their default.
        try? setInt(session, kVTCompressionPropertyKey_MaxFrameDelayCount, 0)
        try setProfile(session)
        try setProperty(session, kVTCompressionPropertyKey_H264EntropyMode, kVTH264EntropyMode_CAVLC)
        try setInt(session, kVTCompressionPropertyKey_AverageBitRate, 6_000_000)
        try setInt(session, kVTCompressionPropertyKey_ExpectedFrameRate, Int(fps))
        try setInt(session, kVTCompressionPropertyKey_MaxKeyFrameInterval, Int(fps))
        try setInt(session, kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration, 1)
        setDataRateLimit(session)
        // Best-effort: prefer encode speed when the property exists on this OS.
        _ = VTSessionSetProperty(
            session,
            key: kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality,
            value: kCFBooleanTrue
        )
    }

    private func setProfile(_ session: VTCompressionSession) throws {
        let profiles = [
            kVTProfileLevel_H264_Baseline_AutoLevel,
            kVTProfileLevel_H264_Baseline_4_1,
            kVTProfileLevel_H264_Baseline_4_0,
        ]
        var last = noErr
        for profile in profiles {
            last = VTSessionSetProperty(session, key: kVTCompressionPropertyKey_ProfileLevel, value: profile)
            if last == noErr {
                return
            }
        }
        throw CameraPipelineError.encoder(last)
    }

    private func setBool(_ session: VTCompressionSession, _ key: CFString, _ value: Bool) throws {
        let status = VTSessionSetProperty(session, key: key, value: value ? kCFBooleanTrue : kCFBooleanFalse)
        if status != noErr {
            throw CameraPipelineError.encoder(status)
        }
    }

    private func setProperty(_ session: VTCompressionSession, _ key: CFString, _ value: CFTypeRef) throws {
        let status = VTSessionSetProperty(session, key: key, value: value)
        if status != noErr {
            throw CameraPipelineError.encoder(status)
        }
    }

    private func setInt(_ session: VTCompressionSession, _ key: CFString, _ value: Int) throws {
        var number = Int32(value)
        let cf = CFNumberCreate(kCFAllocatorDefault, .sInt32Type, &number)
        let status = VTSessionSetProperty(session, key: key, value: cf)
        if status != noErr {
            throw CameraPipelineError.encoder(status)
        }
    }

    private func setDataRateLimit(_ session: VTCompressionSession) {
        var bytes = Int32(937_500)
        var seconds = Int32(1)
        guard let byteCount = CFNumberCreate(kCFAllocatorDefault, .sInt32Type, &bytes),
              let duration = CFNumberCreate(kCFAllocatorDefault, .sInt32Type, &seconds)
        else { return }
        let limits = [byteCount, duration] as CFArray
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_DataRateLimits, value: limits)
    }

    private static func isKeyframe(_ sampleBuffer: CMSampleBuffer) -> Bool {
        guard let attachments = CMSampleBufferGetSampleAttachmentsArray(sampleBuffer, createIfNecessary: false) as NSArray?,
              let dict = attachments.firstObject as? NSDictionary
        else { return true }
        let notSync = dict[kCMSampleAttachmentKey_NotSync] as? Bool ?? false
        return !notSync
    }

    private static func parameterSets(_ sampleBuffer: CMSampleBuffer) -> (sps: Data, pps: Data)? {
        guard let format = CMSampleBufferGetFormatDescription(sampleBuffer) else { return nil }
        var spsPointer: UnsafePointer<UInt8>?
        var spsSize = 0
        var ppsPointer: UnsafePointer<UInt8>?
        var ppsSize = 0
        var count = 0
        let spsStatus = CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
            format,
            parameterSetIndex: 0,
            parameterSetPointerOut: &spsPointer,
            parameterSetSizeOut: &spsSize,
            parameterSetCountOut: &count,
            nalUnitHeaderLengthOut: nil
        )
        let ppsStatus = CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
            format,
            parameterSetIndex: 1,
            parameterSetPointerOut: &ppsPointer,
            parameterSetSizeOut: &ppsSize,
            parameterSetCountOut: nil,
            nalUnitHeaderLengthOut: nil
        )
        guard spsStatus == noErr, ppsStatus == noErr, let spsPointer, let ppsPointer, spsSize > 0, ppsSize > 0 else {
            return nil
        }
        return (Data(bytes: spsPointer, count: spsSize), Data(bytes: ppsPointer, count: ppsSize))
    }

    private static func annexB(_ sampleBuffer: CMSampleBuffer, keyframe: Bool, sps: Data, pps: Data) -> Data? {
        guard let block = CMSampleBufferGetDataBuffer(sampleBuffer) else { return nil }
        var total = 0
        var pointer: UnsafeMutablePointer<Int8>?
        let status = CMBlockBufferGetDataPointer(
            block,
            atOffset: 0,
            lengthAtOffsetOut: nil,
            totalLengthOut: &total,
            dataPointerOut: &pointer
        )
        guard status == kCMBlockBufferNoErr, let pointer, total > 0 else { return nil }
        let avcc = Data(bytes: pointer, count: total)
        var unit = WireProtocol.avccToAnnexB(avcc, lengthSize: nalLengthSize(sampleBuffer))
        guard !unit.isEmpty else { return nil }
        if keyframe, !sps.isEmpty, !pps.isEmpty {
            var prefixed = Data([0, 0, 0, 1])
            prefixed.append(sps)
            prefixed.append(contentsOf: [0, 0, 0, 1])
            prefixed.append(pps)
            prefixed.append(unit)
            unit = prefixed
        }
        return unit
    }

    private static func nalLengthSize(_ sampleBuffer: CMSampleBuffer) -> Int {
        guard let format = CMSampleBufferGetFormatDescription(sampleBuffer) else { return 4 }
        var size: Int32 = 0
        let status = CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
            format,
            parameterSetIndex: 0,
            parameterSetPointerOut: nil,
            parameterSetSizeOut: nil,
            parameterSetCountOut: nil,
            nalUnitHeaderLengthOut: &size
        )
        if status == noErr, size == 1 || size == 2 || size == 4 {
            return Int(size)
        }
        return 4
    }
}

private func h264OutputCallback(
    refcon: UnsafeMutableRawPointer?,
    sourceFrameRefcon: UnsafeMutableRawPointer?,
    status: OSStatus,
    infoFlags: VTEncodeInfoFlags,
    sampleBuffer: CMSampleBuffer?
) {
    guard status == noErr, let sampleBuffer, let refcon else { return }
    let session = Unmanaged<H264Encoder.Session>.fromOpaque(refcon).takeUnretainedValue()
    session.owner?.handleEncoded(sampleBuffer, from: session)
}
