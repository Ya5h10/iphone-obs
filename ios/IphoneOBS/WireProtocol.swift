import Foundation

/// Little-endian IOBS framing. Layout matches PROTOCOL.md and protocol/framing.c.
enum WireProtocol {
    static let beaconPort: UInt16 = 47821
    static let width: UInt16 = 1920
    static let height: UInt16 = 1080
    static let fps: UInt16 = 30

    static func helloFrame(width: UInt16, height: UInt16, fps: UInt16, extradata: Data) -> Data {
        var payload = Data([1])
        appendLE(width, to: &payload)
        appendLE(height, to: &payload)
        appendLE(fps, to: &payload)
        appendLE(UInt32(extradata.count), to: &payload)
        payload.append(extradata)
        return frame(payload)
    }

    static func videoFrame(ptsUs: UInt64, keyframe: Bool, nal: Data) -> Data {
        var payload = Data([2])
        appendLE(ptsUs, to: &payload)
        appendLE(keyframe ? UInt32(1) : UInt32(0), to: &payload)
        appendLE(UInt32(nal.count), to: &payload)
        payload.append(nal)
        return frame(payload)
    }

    static func byeFrame() -> Data {
        frame(Data([3]))
    }

    static func beaconPacket(tcpPort: UInt16, width: UInt16, height: UInt16, fps: UInt16, name: String) -> Data {
        let nameBytes = utf8Prefix(name, maxBytes: 255)
        var packet = Data([0x49, 0x4F, 0x42, 0x53, 0x01])
        appendLE(tcpPort, to: &packet)
        appendLE(width, to: &packet)
        appendLE(height, to: &packet)
        appendLE(fps, to: &packet)
        packet.append(UInt8(nameBytes.count))
        packet.append(nameBytes)
        return packet
    }

    /// ISO/IEC 14496-15 AVCDecoderConfigurationRecord. Multi-byte fields inside the record are big-endian.
    static func avcDecoderConfigurationRecord(sps: Data, pps: Data) -> Data? {
        guard sps.count >= 4, !pps.isEmpty, sps.count <= Int(UInt16.max), pps.count <= Int(UInt16.max) else {
            return nil
        }
        var record = Data()
        record.append(1)
        record.append(sps[1])
        record.append(sps[2])
        record.append(sps[3])
        record.append(0xFF)
        record.append(0xE1)
        record.append(UInt8((sps.count >> 8) & 0xFF))
        record.append(UInt8(sps.count & 0xFF))
        record.append(sps)
        record.append(1)
        record.append(UInt8((pps.count >> 8) & 0xFF))
        record.append(UInt8(pps.count & 0xFF))
        record.append(pps)
        return record
    }

    static func avccToAnnexB(_ data: Data, lengthSize: Int) -> Data {
        guard lengthSize == 1 || lengthSize == 2 || lengthSize == 4 else { return Data() }
        let bytes = [UInt8](data)
        var out = Data()
        var offset = 0
        while offset + lengthSize <= bytes.count {
            var length = 0
            for index in 0..<lengthSize {
                length = (length << 8) | Int(bytes[offset + index])
            }
            offset += lengthSize
            if length <= 0 || offset + length > bytes.count {
                break
            }
            out.append(contentsOf: [0, 0, 0, 1])
            out.append(contentsOf: bytes[offset..<(offset + length)])
            offset += length
        }
        return out
    }

    private static func frame(_ payload: Data) -> Data {
        var out = Data()
        appendLE(UInt32(payload.count), to: &out)
        out.append(payload)
        return out
    }

    private static func appendLE<T: FixedWidthInteger>(_ value: T, to data: inout Data) {
        var little = value.littleEndian
        withUnsafeBytes(of: &little) { data.append(contentsOf: $0) }
    }

    private static func utf8Prefix(_ text: String, maxBytes: Int) -> Data {
        var data = Data()
        for scalar in text.unicodeScalars {
            let encoded = String(scalar).data(using: .utf8) ?? Data()
            if data.count + encoded.count > maxBytes {
                break
            }
            data.append(encoded)
        }
        return data
    }
}
