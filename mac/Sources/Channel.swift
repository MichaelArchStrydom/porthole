// One encrypted connection from a PC. Built on Apple's Network framework.
import CryptoKit
import Foundation
import Network
import SystemConfiguration

struct Message {
    let type: UInt8
    let body: Data
}

final class Channel {
    let connection: NWConnection
    private let queue = DispatchQueue(label: "porthole.channel", qos: .userInteractive)
    private let lock = NSLock()
    private var tx = CipherState(), rx = CipherState()
    private var inbox = Data()
    private var queued = 0
    private var closed = false
    private var most = maxBeforeTrust  // used only by the task that receives
    private(set) var remoteStatic = Data()
    private(set) var hash = Data()
    var onClose: (() -> Void)?  // called once, on `queue`
    private var onDrained: (() -> Void)?

    init(_ connection: NWConnection) { self.connection = connection }

    /// `f` runs whenever there is room for more video.
    func whenDrained(_ f: @escaping () -> Void) { queue.async { self.onDrained = f } }
    func start() {
        connection.stateUpdateHandler = { [weak self] state in
            switch state {
            case .failed, .cancelled: self?.finish()
            default: break
            }
        }
        connection.start(queue: queue)
    }
    func close() {
        connection.cancel()
        queue.async { self.finish() }
    }
    private func finish() {
        lock.lock()
        let first = !closed
        closed = true
        lock.unlock()
        if first {
            onClose?()
            onClose = nil
            onDrained = nil
            connection.cancel()
        }
    }
    var isClosed: Bool {
        lock.lock()
        defer { lock.unlock() }
        return closed
    }
    /// Bytes handed to the system but not yet sent. Video waits while this is large, so what you see stays current.
    var backlog: Int {
        lock.lock()
        defer { lock.unlock() }
        return queued
    }

    private func read(_ n: Int) async throws -> Data {
        if n == 0 { return Data() }
        return try await withCheckedThrowingContinuation { (c: CheckedContinuation<Data, Error>) in
            connection.receive(minimumIncompleteLength: n, maximumLength: n) { data, _, _, error in
                if let d = data, d.count == n {
                    c.resume(returning: d)
                } else {
                    c.resume(throwing: (error as Error?) ?? PortholeError("The connection was closed"))
                }
            }
        }
    }
    private func rawSend(_ d: Data) {
        let n = d.count
        lock.lock()
        queued += n
        lock.unlock()
        connection.send(
            content: d,
            completion: .contentProcessed { [weak self] error in
                guard let self = self else { return }
                self.lock.lock()
                self.queued -= n
                let left = self.queued
                self.lock.unlock()
                // completions arrive on `queue`
                if error != nil { self.connection.cancel() } else if left < 200_000 { self.onDrained?() }
            })
    }

    func handshake(identity: NoiseXX.Private) async throws {
        let hs = NoiseXX(initiator: false, staticKey: identity, prologue: prologue)
        while !hs.done {
            let len = [UInt8](try await read(2))
            let n = Int(len[0]) << 8 | Int(len[1])
            if n > 1024 { throw PortholeError("not a Porthole PC") }
            _ = try hs.read(try await read(n))
            if hs.done { break }
            let reply = try hs.write()
            rawSend(Data([UInt8(reply.count >> 8), UInt8(reply.count & 255)]) + reply)
        }
        tx = hs.sendCipher
        rx = hs.recvCipher
        remoteStatic = hs.remoteStatic
        hash = hs.hash
    }

    /// Safe from any thread. Encrypting happens in order on the channel's own queue.
    func send(_ type: UInt8, _ body: Data = Data()) {
        queue.async {
            if self.isClosed || body.count + 1 > maxMessage { return }
            var plain = Writer().u32(UInt32(body.count + 1)).u8(type).data
            plain.append(body)
            let chunk = 65535 - 16
            var wire = Data(capacity: plain.count + (plain.count / chunk + 1) * 18)
            var i = 0
            do {
                while i < plain.count {
                    let end = min(i + chunk, plain.count)
                    let c = try self.tx.seal(plain.subdata(in: i..<end))
                    wire.append(UInt8(c.count >> 8))
                    wire.append(UInt8(c.count & 255))
                    wire.append(c)
                    i = end
                }
                self.rawSend(wire)
            } catch { self.connection.cancel() }
        }
    }
    private func need(_ n: Int) async throws {
        while inbox.count < n {
            let len = [UInt8](try await read(2))
            inbox.append(try rx.open(try await read(Int(len[0]) << 8 | Int(len[1]))))
        }
    }
    /// Call from the receiving task once the PC has proved who it is.
    func trusted() { most = maxMessage }
    func receive() async throws -> Message {
        try await need(4)
        let n = Int(try Reader(Data(inbox.prefix(4))).u32())
        if n < 1 || n > most { throw PortholeError("bad message") }
        try await need(4 + n)
        let m = Data(inbox.dropFirst(4).prefix(n))
        inbox = Data(inbox.dropFirst(4 + n))
        return Message(type: m[0], body: Data(m.dropFirst()))
    }
}

/// An address as plain bytes, so the same computer always looks the same: 4 for IPv4 (also when wrapped in IPv6),
/// otherwise 16.
func addressBytes(_ endpoint: NWEndpoint) -> [UInt8] {
    guard case let .hostPort(host, _) = endpoint else { return [] }
    switch host {
    case .ipv4(let a): return plainAddress([UInt8](a.rawValue))
    case .ipv6(let a): return plainAddress([UInt8](a.rawValue))
    default: return []
    }
}
func plainAddress(_ b: [UInt8]) -> [UInt8] {
    guard b.count == 16 else { return b }
    if b[0..<10].allSatisfy({ $0 == 0 }) && b[10] == 0xFF && b[11] == 0xFF { return Array(b[12...]) }
    // macOS keeps an interface number in here
    if b[0] == 0xFE && (b[1] & 0xC0) == 0x80 {
        var c = b
        c[2] = 0
        c[3] = 0
        return c
    }
    return b
}
/// Porthole may record the screen and type. A program on this Mac that isn't allowed to could otherwise borrow that
/// by connecting here itself.
func isThisMac(_ b: [UInt8]) -> Bool {
    if b.isEmpty || (b.count == 4 && (b[0] == 127 || b[0] == 0))
        || (b.count == 16 && b[0..<15].allSatisfy({ $0 == 0 }) && b[15] <= 1)
    {
        return true
    }
    guard let own = ownNetworks() else { return true }  // can't tell: assume the worst
    return own.contains { $0.address == b }
}
/// One of this Mac's own addresses, and which part of it names the network.
struct Net {
    let name: String, address: [UInt8], mask: [UInt8]
    func holds(_ b: [UInt8]) -> Bool {
        // a network of "everything" isn't one
        guard b.count == address.count, mask.count == b.count,
            mask.reduce(0, { $0 + $1.nonzeroBitCount }) >= (b.count == 4 ? 8 : 48)
        else { return false }
        return zip(zip(b, address), mask).allSatisfy { ($0.0 ^ $0.1) & $1 == 0 }
    }
}
func ownNetworks() -> [Net]? {
    var list: UnsafeMutablePointer<ifaddrs>?, out: [Net] = []
    guard getifaddrs(&list) == 0 else { return nil }
    defer { freeifaddrs(list) }
    // masks can be cut short: what's missing is zero
    func bytes(_ a: UnsafeMutablePointer<sockaddr>?, _ v6: Bool) -> [UInt8] {
        guard let a = a else { return [] }
        let raw = UnsafeRawPointer(a), from = v6 ? 8 : 4, len = Int(a.pointee.sa_len)
        return (from..<from + (v6 ? 16 : 4)).map { $0 < len ? raw.load(fromByteOffset: $0, as: UInt8.self) : 0 }
    }
    var p = list
    while let i = p {
        p = i.pointee.ifa_next
        guard let a = i.pointee.ifa_addr,
            a.pointee.sa_family == UInt8(AF_INET) || a.pointee.sa_family == UInt8(AF_INET6),
            Int32(i.pointee.ifa_flags) & IFF_UP != 0
        else { continue }
        let v6 = a.pointee.sa_family == UInt8(AF_INET6)
        out.append(
            Net(
                name: String(cString: i.pointee.ifa_name), address: plainAddress(bytes(a, v6)),
                mask: bytes(i.pointee.ifa_netmask, v6)))
    }
    return out
}
/// The routers this Mac uses. nil if macOS won't say.
func routers() -> [[UInt8]]? {
    guard let store = SCDynamicStoreCreate(nil, "Porthole" as CFString, nil, nil),
        let found = SCDynamicStoreCopyMultiple(
            store, nil, ["State:/Network/Service/[^/]+/IPv4", "State:/Network/Service/[^/]+/IPv6"] as CFArray)
            as? [String: [String: Any]]
    else { return nil }
    return found.values.compactMap {
        ($0["Router"] as? String).flatMap { r in
            IPv4Address(r).map { [UInt8]($0.rawValue) } ?? IPv6Address(r).map { plainAddress([UInt8]($0.rawValue)) }
        }
    }
}
/// Who may connect: computers on a network this Mac is plugged into or has joined by Wi-Fi, and your own Tailscale
/// devices. Nobody else gets as far
/// as sending a byte. A private-looking address isn't enough: work VPNs, large shared networks and internet
/// providers use those as well.
func isNear(_ b: [UInt8], over: String?, nets: [Net], routers: [[UInt8]]) -> Bool {
    // providers use 100.64… too: it only counts if Tailscale is running here
    if b.count == 4 && b[0] == 100 && (64...127).contains(b[1]) || b.count == 16 && Array(b[0..<6]) == tailscaleV6 {
        return nets.contains {
            $0.name.hasPrefix("utun") && $0.address.count == 16 && Array($0.address[0..<6]) == tailscaleV6
        }
    }
    guard b.count == 4 ? isLocalV4(b) && b[0] != 127 : isLocalV6(b) else { return false }
    // some routers pass on forwarded internet connections as if they were their own
    if routers.contains(b) { return false }
    // Wi-Fi, cable, or the Mac sharing its connection; not VPNs
    let cards = nets.filter { $0.name.hasPrefix("en") || $0.name.hasPrefix("bridge") }
    // means nothing without knowing where it came in
    if b.count == 16 && b[0] == 0xFE { return cards.contains { $0.name == over } }
    return cards.contains { $0.holds(b) }
}
let tailscaleV6: [UInt8] = [0xFD, 0x7A, 0x11, 0x5C, 0xA1, 0xE0]
func isNear(_ endpoint: NWEndpoint) -> Bool {
    guard case let .hostPort(host, _) = endpoint, let nets = ownNetworks(), let r = routers() else { return false }
    var over: String?
    if case let .ipv6(a) = host { over = a.interface?.name }
    return isNear(addressBytes(endpoint), over: over, nets: nets, routers: r)
}
/// Addresses that are never used on the open internet.
func isLocalV4(_ b: [UInt8]) -> Bool {
    guard b.count == 4 else { return false }
    return b[0] == 10 || b[0] == 127 || (b[0] == 172 && (16...31).contains(b[1])) || (b[0] == 192 && b[1] == 168)
        || (b[0] == 169 && b[1] == 254) || (b[0] == 100 && (64...127).contains(b[1]))
}
func isLocalV6(_ b: [UInt8]) -> Bool {
    guard b.count == 16 else { return false }
    if b[0..<10].allSatisfy({ $0 == 0 }) && b[10] == 0xFF && b[11] == 0xFF { return isLocalV4(Array(b[12...])) }
    return (b[0] & 0xFE) == 0xFC || (b[0] == 0xFE && (b[1] & 0xC0) == 0x80)
        || (b[0..<15].allSatisfy { $0 == 0 } && b[15] == 1)
}
