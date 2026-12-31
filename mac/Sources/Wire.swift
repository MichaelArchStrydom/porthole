// Messages: numbers and little-endian reading/writing. docs/PROTOCOL.md describes each one.
import Foundation

enum Msg {
    static let hello: UInt8 = 0x01, pairCommit: UInt8 = 0x02, pairNonce: UInt8 = 0x03, pairReveal: UInt8 = 0x04,
        pairConfirm: UInt8 = 0x05, ready: UInt8 = 0x06
    static let listApps: UInt8 = 0x10, openApp: UInt8 = 0x11, stopApp: UInt8 = 0x12, quitApp: UInt8 = 0x13,
        goDesktop: UInt8 = 0x14, barWatch: UInt8 = 0x15, barPress: UInt8 = 0x16, barClose: UInt8 = 0x17
    static let winStream: UInt8 = 0x20, winPause: UInt8 = 0x21, winResize: UInt8 = 0x22, winClose: UInt8 = 0x23,
        winFocus: UInt8 = 0x24, winKeyframe: UInt8 = 0x25
    static let mouse: UInt8 = 0x30, scroll: UInt8 = 0x31, key: UInt8 = 0x32, text: UInt8 = 0x33
    static let clip: UInt8 = 0x41, menuGet: UInt8 = 0x50, menuPick: UInt8 = 0x51, ping: UInt8 = 0x7E
    static let app: UInt8 = 0x90, appIcon: UInt8 = 0x91, appsDone: UInt8 = 0x92, desktops: UInt8 = 0x93,
        windows: UInt8 = 0x94, bar: UInt8 = 0x95, barPicture: UInt8 = 0x96, power: UInt8 = 0x97, frontApp: UInt8 = 0x98,
        barOpened: UInt8 = 0x99
    static let winOpen: UInt8 = 0xA0, winUpdate: UInt8 = 0xA1, winGone: UInt8 = 0xA2, video: UInt8 = 0xA3,
        cursor: UInt8 = 0xA4
    static let menu: UInt8 = 0xB0, notice: UInt8 = 0xE0, pong: UInt8 = 0xFE
}
let portholePort: UInt16 = 47800
let protocolVersion: UInt32 = 1
let prologue = "Porthole/1"
let maxMessage = 32 << 20
let maxBeforeTrust = 4096  // the same, until the other computer has proved who it is

final class Writer {
    private(set) var data = Data()
    @discardableResult func u8(_ v: UInt8) -> Writer {
        data.append(v)
        return self
    }
    @discardableResult func flag(_ v: Bool) -> Writer { u8(v ? 1 : 0) }
    @discardableResult func u16(_ v: UInt16) -> Writer {
        withUnsafeBytes(of: v.littleEndian) { data.append(contentsOf: $0) }
        return self
    }
    @discardableResult func u32(_ v: UInt32) -> Writer {
        withUnsafeBytes(of: v.littleEndian) { data.append(contentsOf: $0) }
        return self
    }
    @discardableResult func u64(_ v: UInt64) -> Writer {
        withUnsafeBytes(of: v.littleEndian) { data.append(contentsOf: $0) }
        return self
    }
    @discardableResult func f32(_ v: CGFloat) -> Writer { u32(Float(v).bitPattern) }
    @discardableResult func str(_ s: String) -> Writer { blob(Data(s.utf8)) }
    @discardableResult func blob(_ d: Data) -> Writer {
        u32(UInt32(d.count))
        data.append(d)
        return self
    }
    @discardableResult func raw(_ d: Data) -> Writer {
        data.append(d)
        return self
    }
}

// Every read is bounds-checked: a malformed message throws.
final class Reader {
    private let b: [UInt8]
    private var i = 0
    init(_ d: Data) { b = [UInt8](d) }
    var atEnd: Bool { i >= b.count }
    private func take(_ n: Int) throws -> ArraySlice<UInt8> {
        guard n >= 0, n <= b.count - i else { throw PortholeError("message is shorter than it claims") }
        defer { i += n }
        return b[i..<(i + n)]
    }
    private func int(_ n: Int) throws -> UInt64 {
        var v: UInt64 = 0
        for (k, x) in try take(n).enumerated() { v |= UInt64(x) << UInt64(8 * k) }
        return v
    }
    func u8() throws -> UInt8 { UInt8(try int(1)) }
    func u16() throws -> UInt16 { UInt16(try int(2)) }
    func u32() throws -> UInt32 { UInt32(try int(4)) }
    func u64() throws -> UInt64 { try int(8) }
    func f32() throws -> CGFloat {
        let f = Float(bitPattern: try u32())
        guard f.isFinite else { throw PortholeError("not a number") }
        return CGFloat(f)
    }
    func str() throws -> String { String(decoding: try take(Int(try u32())), as: UTF8.self) }
    func blob() throws -> Data { Data(try take(Int(try u32()))) }
}

struct Mods: OptionSet {
    let rawValue: UInt16
    static let shift = Mods(rawValue: 1), control = Mods(rawValue: 2), option = Mods(rawValue: 4),
        command = Mods(rawValue: 8), caps = Mods(rawValue: 16)
}
