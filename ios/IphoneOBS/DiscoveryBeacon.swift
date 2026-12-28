import Darwin
import Foundation

/// UDP broadcast every 1s to 255.255.255.255:47821, plus each interface broadcast.
final class DiscoveryBeacon {
    var onError: ((String) -> Void)?

    private let queue = DispatchQueue(label: "iobs.beacon")
    private var fd: Int32 = -1
    private var timer: DispatchSourceTimer?
    private var name = "iPhone"
    private var port: UInt16 = 0
    private var reportedError = false

    func setName(_ value: String) {
        queue.async { self.name = value }
    }

    func start(port: UInt16) {
        queue.sync {
            self.port = port
            self.reportedError = false
            self.openSocket()
            self.armTimer()
        }
    }

    func stop() {
        queue.sync {
            self.timer?.cancel()
            self.timer = nil
            if self.fd >= 0 {
                close(self.fd)
                self.fd = -1
            }
        }
    }

    private func openSocket() {
        if fd >= 0 {
            return
        }
        fd = socket(AF_INET, SOCK_DGRAM, 0)
        guard fd >= 0 else {
            report("UDP socket failed (errno \(errno)).")
            return
        }
        var one: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, socklen_t(MemoryLayout<Int32>.size))
        let flags = fcntl(fd, F_GETFL, 0)
        if flags >= 0 {
            _ = fcntl(fd, F_SETFL, flags | O_NONBLOCK)
        }
    }

    private func armTimer() {
        timer?.cancel()
        let timer = DispatchSource.makeTimerSource(queue: queue)
        timer.schedule(deadline: .now(), repeating: 1.0)
        timer.setEventHandler { [weak self] in
            self?.sendOnce()
        }
        self.timer = timer
        timer.resume()
        sendOnce()
    }

    private func sendOnce() {
        guard fd >= 0, port != 0 else { return }
        let trimmed = name.trimmingCharacters(in: .whitespacesAndNewlines)
        let shown = trimmed.isEmpty ? "iPhone" : trimmed
        let packet = WireProtocol.beaconPacket(
            tcpPort: port,
            width: WireProtocol.width,
            height: WireProtocol.height,
            fps: WireProtocol.fps,
            name: shown
        )
        let destinations = broadcastDestinations()
        var delivered = false
        var lastErrno: Int32 = 0
        packet.withUnsafeBytes { raw in
            guard let base = raw.baseAddress else { return }
            for var dest in destinations {
                let sent = withUnsafePointer(to: &dest) { pointer -> ssize_t in
                    pointer.withMemoryRebound(to: sockaddr.self, capacity: 1) { address in
                        sendto(fd, base, raw.count, 0, address, socklen_t(MemoryLayout<sockaddr_in>.size))
                    }
                }
                if sent == raw.count {
                    delivered = true
                } else {
                    lastErrno = errno
                }
            }
        }
        if delivered {
            reportedError = false
        } else if !reportedError {
            reportedError = true
            report("UDP broadcast failed (errno \(lastErrno)). Enable Multicast Networking and local network permission.")
        }
    }

    private func report(_ message: String) {
        DispatchQueue.main.async { self.onError?(message) }
    }

    private func broadcastDestinations() -> [sockaddr_in] {
        var result: [sockaddr_in] = []
        var limited = sockaddr_in()
        memset(&limited, 0, MemoryLayout<sockaddr_in>.size)
        limited.sin_family = sa_family_t(AF_INET)
        limited.sin_port = WireProtocol.beaconPort.bigEndian
        inet_pton(AF_INET, "255.255.255.255", &limited.sin_addr)
        result.append(limited)

        var list: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&list) == 0 else { return result }
        defer { freeifaddrs(list) }
        var cursor = list
        while let current = cursor {
            cursor = current.pointee.ifa_next
            let flags = Int32(current.pointee.ifa_flags)
            if (flags & IFF_UP) == 0 || (flags & IFF_BROADCAST) == 0 || (flags & IFF_LOOPBACK) != 0 {
                continue
            }
            // Darwin's `ifa_broadaddr` is a C macro for `ifa_dstaddr`, which Swift does not import.
            guard let broadcast = current.pointee.ifa_dstaddr,
                  broadcast.pointee.sa_family == sa_family_t(AF_INET)
            else { continue }
            var address = broadcast.withMemoryRebound(to: sockaddr_in.self, capacity: 1) { $0.pointee }
            address.sin_port = WireProtocol.beaconPort.bigEndian
            if result.contains(where: { $0.sin_addr.s_addr == address.sin_addr.s_addr }) {
                continue
            }
            result.append(address)
        }
        return result
    }
}
