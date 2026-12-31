// `Porthole --selftest noise_vectors.txt` : run by build.sh. Proves this Mac build speaks exactly the same
// encryption as the PC.
import AppKit
import CryptoKit
import Foundation

func runSelfTest(_ path: String) -> Bool {
    var ok = true
    func check(_ good: Bool, _ name: String) {
        print((good ? "ok    " : "FAIL  ") + name)
        if !good { ok = false }
    }
    guard let file = try? String(contentsOfFile: path, encoding: .utf8) else {
        print("FAIL  cannot read \(path)")
        return false
    }
    var v: [String: String] = [:]
    for line in file.split(whereSeparator: { $0.isNewline }) {
        let p = line.split(separator: " ")
        if p.count == 2 { v[String(p[0])] = String(p[1]) }
    }
    func bytes(_ name: String) -> Data {
        var d = Data(), s = Substring(v[name] ?? "")
        while s.count >= 2 {
            d.append(UInt8(s.prefix(2), radix: 16) ?? 0)
            s = s.dropFirst(2)
        }
        return d
    }
    do {
        func key(_ n: String) throws -> NoiseXX.Private { try NoiseXX.Private(rawRepresentation: bytes("priv_" + n)) }
        let i = NoiseXX(initiator: true, staticKey: try key("si"), prologue: prologue, fixedEphemeral: try key("ei"))
        let r = NoiseXX(initiator: false, staticKey: try key("sr"), prologue: prologue, fixedEphemeral: try key("er"))
        let m1 = try i.write()
        check(m1 == bytes("msg1"), "handshake message 1")
        _ = try r.read(m1)
        let m2 = try r.write(Data("hello from the mac".utf8))
        check(m2 == bytes("msg2"), "handshake message 2")
        let p2 = try i.read(m2)
        check(p2 == Data("hello from the mac".utf8), "message 2 decrypts")
        let m3 = try i.write(Data("hello from the pc".utf8))
        check(m3 == bytes("msg3"), "handshake message 3")
        let p3 = try r.read(m3)
        check(p3 == Data("hello from the pc".utf8), "message 3 decrypts")
        check(i.hash == bytes("hash") && r.hash == i.hash, "handshake hash")
        check(r.remoteStatic == bytes("pub_si") && i.remoteStatic == bytes("pub_sr"), "identities")
        var a = i.sendCipher, b = r.sendCipher
        let first = try a.seal(Data("first".utf8)), second = try a.seal(Data("second".utf8)),
            answer = try b.seal(Data("reply".utf8))
        check(first == bytes("i2r_0") && second == bytes("i2r_1"), "PC to Mac records")
        check(answer == bytes("r2i_0"), "Mac to PC records")
        check(pairCommit(hostNonce: bytes("nonce_h"), hash: i.hash) == bytes("commit"), "pairing commitment")
        check(
            pairCode(hash: i.hash, hostNonce: bytes("nonce_h"), viewerNonce: bytes("nonce_v")) == v["sas"],
            "pairing code")
        var bad = m1
        bad[5] ^= 1
        let i2 = NoiseXX(initiator: true, staticKey: try key("si"), prologue: prologue),
            r2 = NoiseXX(initiator: false, staticKey: try key("sr"), prologue: prologue)
        _ = try i2.write()
        _ = try r2.read(bad)
        let reply = try r2.write()
        check((try? i2.read(reply)) == nil, "tampering is rejected")
    } catch { check(false, "encryption threw: \(error)") }
    check(
        isLocalV4([192, 168, 1, 5]) && isLocalV4([10, 0, 0, 1]) && isLocalV4([172, 31, 0, 1])
            && isLocalV4([100, 65, 1, 1]), "home and Tailscale addresses are allowed")
    check(
        !isLocalV4([8, 8, 8, 8]) && !isLocalV4([172, 32, 0, 1]) && !isLocalV4([100, 128, 0, 1])
            && !isLocalV4([192, 169, 0, 1]), "internet addresses are refused")
    let mapped = [UInt8](repeating: 0, count: 10) + [0xFF, 0xFF]
    let zeros = [UInt8](repeating: 0, count: 14), linkLocal: [UInt8] = [0xFE, 0x80], global: [UInt8] = [0x20, 0x01],
        home: [UInt8] = [192, 168, 0, 2], dns: [UInt8] = [8, 8, 8, 8]
    check(isLocalV6(mapped + home), "home address inside IPv6 is allowed")
    check(!isLocalV6(mapped + dns), "internet address inside IPv6 is refused")
    check(isLocalV6(linkLocal + zeros), "link-local IPv6 is allowed")
    check(!isLocalV6(global + zeros), "public IPv6 is refused")
    let m24: [UInt8] = [255, 255, 255, 0],
        ts = Net(
            name: "utun2", address: [0xFD, 0x7A, 0x11, 0x5C, 0xA1, 0xE0] + [UInt8](repeating: 1, count: 10),
            mask: [UInt8](repeating: 255, count: 6) + [UInt8](repeating: 0, count: 10))
    let ula: [UInt8] = [0xFD, 0x12, 0x34, 0x56, 0x78, 0x9A, 0, 1], ones8 = [UInt8](repeating: 255, count: 8),
        zeros8 = [UInt8](repeating: 0, count: 8)
    let house = [
        Net(name: "lo0", address: [127, 0, 0, 1], mask: [255, 0, 0, 0]),
        Net(name: "en0", address: [192, 168, 1, 20], mask: m24),
        Net(name: "en0", address: ula + zeros8, mask: ones8 + zeros8),
        Net(name: "utun7", address: [10, 8, 0, 5], mask: m24),
        Net(name: "en9", address: [10, 0, 0, 1], mask: [0, 0, 0, 0]),
    ]
    func near(_ b: [UInt8], over: String? = nil, tailscale: Bool = true) -> Bool {
        isNear(
            b, over: over,
            nets: house
                + (tailscale ? [ts, Net(name: "utun2", address: [100, 64, 0, 10], mask: [255, 255, 255, 255])] : []),
            routers: [[192, 168, 1, 1]])
    }
    check(
        near([192, 168, 1, 30]) && near(ula + [UInt8](repeating: 9, count: 8)) && near(linkLocal + zeros, over: "en0"),
        "computers on the Mac's own network may connect")
    check(
        near([100, 65, 1, 1]) && near([0xFD, 0x7A, 0x11, 0x5C, 0xA1, 0xE0] + [UInt8](repeating: 7, count: 10)),
        "and Tailscale devices")
    check(
        !near([100, 65, 1, 1], tailscale: false)
            && !near([0xFD, 0x7A, 0x11, 0x5C, 0xA1, 0xE0] + [UInt8](repeating: 7, count: 10), tailscale: false),
        "Tailscale-like addresses are refused when Tailscale isn't running")
    check(
        !near([192, 168, 2, 5]) && !near([172, 16, 0, 9]) && !near([10, 0, 0, 7])
            && !near([0xFD, 0x99] + [UInt8](repeating: 3, count: 14)),
        "private addresses from other networks are refused")
    check(
        !near([10, 8, 0, 9]) && !near(linkLocal + zeros, over: "utun7") && !near(linkLocal + zeros, over: "awdl0")
            && !near(linkLocal + zeros), "so is another VPN, and anything nearby over AirDrop's link")
    check(!near([192, 168, 1, 1]), "and the router, which could be passing on the internet")
    check(
        !near([203, 0, 113, 9]) && !near(global + zeros) && !near([]) && !near([127, 0, 0, 1])
            && !isNear([192, 168, 1, 30], over: nil, nets: [], routers: []),
        "and the internet itself, or anyone when the Mac has no network")
    check(
        (ownNetworks() ?? []).contains { $0.name == "lo0" && $0.holds([127, 0, 0, 1]) && !$0.holds([128, 0, 0, 1]) }
            && routers() != nil, "macOS says which networks and routers there are")
    let plain = (0x04...0x1D).map { macKeyCodes[UInt16($0)]! } + (0x1E...0x38).map { macKeyCodes[UInt16($0)]! }
    check(
        plain.allSatisfy { ownFlags($0) == [] } && ownFlags(macKeyCodes[0x50]!).contains(.maskSecondaryFn)
            && ownFlags(macKeyCodes[0x4A]!) == .maskSecondaryFn && ownFlags(macKeyCodes[0x5C]!) == .maskNumericPad,
        "letters never count as pressed with the Globe key")
    func grey(
        _ change: (UnsafeMutablePointer<UInt8>, UnsafeMutablePointer<UInt8>, Int, Int) -> Void = { _, _, _, _ in },
        height: Int = 50
    ) -> CVPixelBuffer {
        var b: CVPixelBuffer?
        CVPixelBufferCreate(nil, 98, height, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, nil, &b)
        let p = b!
        CVPixelBufferLockBaseAddress(p, [])
        defer { CVPixelBufferUnlockBaseAddress(p, []) }
        let y = CVPixelBufferGetBaseAddressOfPlane(p, 0)!.assumingMemoryBound(to: UInt8.self),
            c = CVPixelBufferGetBaseAddressOfPlane(p, 1)!.assumingMemoryBound(to: UInt8.self),
            i = CVPixelBufferGetBytesPerRowOfPlane(p, 0), j = CVPixelBufferGetBytesPerRowOfPlane(p, 1)
        memset(y, 90, i * height)
        memset(c, 128, j * height / 2)
        change(y, c, i, j)
        return p
    }
    check(samePicture(grey(), grey()), "an unchanged picture is recognised")
    check(
        !samePicture(grey(), grey({ y, _, i, _ in y[49 * i + 97] = 91 }))
            && !samePicture(grey(), grey({ _, c, _, j in c[24 * j + 97] = 129 }))
            && !samePicture(grey(), grey({ y, _, _, _ in y[0] = 91 })),
        "one changed dot, even in the last corner, counts as a change")
    check(!samePicture(grey(), grey(height: 48)), "a picture of another size counts as a change")
    let
        wifi = MenuBar.item(
            id: "com.apple.menuextra.wifi", about: "Wi‑Fi, connected, 3 bars", value: "", title: "",
            app: "com.apple.MenuBarAgent", appName: "MenuBarAgent"),
        cell = MenuBar.item(
            id: "com.apple.menuextra.battery", about: "Battery", value: "75%, charging", title: "", app: "x",
            appName: "x")
    let other = MenuBar.item(id: "", about: "", value: "0", title: "", app: "com.x.y", appName: "Some App")
    check(
        wifi.name == "Wi‑Fi" && wifi.detail == "connected, 3 bars" && cell.name == "Battery"
            && cell.detail == "75%, charging" && other.key == "com.x.y" && other.name == "Some App"
            && other.detail == "" && other.press
            && MenuBar.item(
                id: "av-module-pill-FB2B300B-FC46-4264-BD74-139418653F69", about: "AV Controls", value: "", title: "",
                app: "x", appName: "x"
            ).key == "av-module-pill", "menu bar items get a steady name and a changing detail")
    var tiles = [UInt8](repeating: 0, count: 100 * 100 * 4)
    for y in 10..<90 {
        for x in 10..<90 {
            tiles[(y * 100 + x) * 4 + 3] = 255
            if x > 20 && x < 50 && y > 20 && y < 50 { for k in 0..<3 { tiles[(y * 100 + x) * 4 + k] = 60 } }
        }
    }
    let glass = Popup.find(tiles, 100, 100, 400)
    for n in stride(from: 0, to: tiles.count, by: 4) where tiles[n + 3] > 0 {
        tiles[n] = 40
        tiles[n + 3] = 160
    }
    check(
        glass?.glass == true && glass?.left == 10 && Popup.find(tiles, 100, 100, 400)?.glass == false,
        "Control Centre's loose tiles are told apart from a menu")
    func desk(_ id: UInt64, _ on: Bool = false, row: Int = 0) -> Desktop {
        Desktop(id: id, key: "k\(id)", showing: on, fullScreen: false, group: row)
    }
    let row = [desk(1), desk(3, true), desk(4), desk(9), desk(20, true, row: 1), desk(21, row: 1)]
    check(
        Desktops.steps(to: 1, in: row) == -1 && Desktops.steps(to: 9, in: row) == 2
            && Desktops.steps(to: 3, in: row) == 0 && Desktops.steps(to: 21, in: row) == 1
            && Desktops.steps(to: 5, in: row) == nil, "the way to each desktop is counted right")
    func win(_ id: CGWindowID, _ pid: pid_t, _ r: CGRect, _ name: String, layer: Int = 0) -> Seen {
        Seen(wid: id, pid: pid, layer: layer, frame: r, name: name)
    }
    let big = CGRect(x: 0, y: 0, width: 800, height: 600), sheet = CGRect(x: 200, y: 20, width: 300, height: 200)
    let listed = WindowTracker.summary(
        [
            win(9, 1, big, "B"), win(2, 1, big, "A"), win(3, 1, sheet, ""),
            win(4, 1, CGRect(x: 10, y: 5, width: 66, height: 20), ""), win(5, 1, big, "menu", layer: 101),
            win(6, 2, big, "no app"), win(7, 3, big, ""),
        ], on: [2: [1], 9: [1, 3]], minimised: [9]
    ) { $0 == 2 ? nil : "app\($0)" }
    check(
        listed == [
            WindowItem(wid: 2, app: "app1", title: "A", minimised: false, on: [1]),
            WindowItem(wid: 7, app: "app3", title: "", minimised: false, on: []),
            WindowItem(wid: 9, app: "app1", title: "B", minimised: true, on: [1, 3]),
        ], "the window list has real windows only, in a steady order")
    check(
        isThisMac([127, 0, 0, 1]) && isThisMac(plainAddress(mapped + [127, 0, 0, 1]))
            && isThisMac([UInt8](repeating: 0, count: 15) + [1]) && isThisMac([]),
        "programs on this Mac can't connect to it")
    let mine = localAddresses().map { $0.split(separator: ".").compactMap { UInt8($0) } }
    check(
        mine.allSatisfy { isThisMac($0) } && !isThisMac([192, 0, 2, 77]) && !isThisMac(linkLocal + zeros),
        "nor through its own network address, but other computers can")
    var header = Data([
        0x89, 0x50, 0x4E, 0x47, 13, 10, 26, 10, 0, 0, 0, 13, 0x49, 0x48, 0x44, 0x52, 0, 0, 0, 40, 0, 0, 0, 30,
    ])
    header.append(Data(count: 40))
    check(
        Clip.pngSize(header)! == (40, 30) && Clip.pngSize(Data(count: 90)) == nil
            && Clip.pngSize(header.prefix(30)) == nil, "only real PNG pictures are accepted")
    header[18] = 0x7F
    header[22] = 0x7F
    check(Clip.pngSize(header) == nil, "pictures claiming an absurd size are refused")
    let expected: [UInt16: UInt16] = [0x04: 0x00, 0x1D: 0x06, 0x28: 0x24, 0x52: 0x7E, 0xE3: 0x37]
    check(
        expected.allSatisfy { macKeyCodes[$0.key] == $0.value } && macKeyCodes.count == 103,
        "key codes (\(macKeyCodes.count))")
    let w = Writer().u8(7).u16(513).u32(70000).u64(1 << 40).f32(1.5).str("é⌘").blob(Data([1, 2]))
    let q = Reader(w.data)
    do {
        let a = try q.u8(), b = try q.u16(), c = try q.u32(), d = try q.u64(), f = try q.f32(), s = try q.str(),
            e = try q.blob()
        check(a == 7 && b == 513 && c == 70000, "small numbers survive writing and reading")
        check(
            d == UInt64(1) << 40 && f == 1.5 && s == "é⌘" && e == Data([1, 2]), "big numbers, text and data survive too"
        )
    } catch { check(false, "reading threw: \(error)") }
    // On a private pasteboard, so the real one is left alone.
    let board = NSPasteboard.withUniqueName()
    defer { board.releaseGlobally() }
    // the same bytes are in unit_clip.cpp
    let sample = Data([
        1, 9, 0, 0, 0, 0x68, 0xC3, 0xA9, 0x0A, 0xE2, 0x8C, 0x98, 0x21, 0x0A, 2, 8, 0, 0, 0, 0x3C, 0x62, 0x3E, 0x68,
        0x3C, 0x2F, 0x62, 0x3E, 9, 1, 0, 0, 0, 7,
    ])
    try? Clip.write(sample, board)
    check(
        board.string(forType: .string) == "hé\n⌘!\n"
            && board.string(forType: .html) == "<meta charset=\"utf-8\"><b>h</b>",
        "text and HTML from the PC can be pasted")
    let back = Clip.read(board).map { Reader($0) }
    check(
        (try? back?.u8()) == 1 && (try? back?.str()) == "hé\n⌘!\n" && (try? back?.u8()) == 2,
        "copied text and HTML go back the same")
    let dot = NSImage(size: NSSize(width: 3, height: 2), flipped: false) { r in
        NSColor.red.setFill()
        r.fill()
        return true
    }
    board.clearContents()
    board.writeObjects([dot])
    let shot = Clip.read(board).map { Reader($0) }
    let kind = try? shot?.u8(), png = (try? shot?.blob()) ?? Data()
    check(kind == 4 && png.starts(with: [0x89, 0x50, 0x4E, 0x47]), "a copied picture is sent as PNG")
    if kind == 4 { try? Clip.write(Writer().u8(4).blob(png).data, board) }
    check(board.data(forType: .png) == png && board.data(forType: .tiff) != nil, "a picture from the PC can be pasted")
    board.clearContents()
    board.setString("secret", forType: .string)
    board.setString("", forType: NSPasteboard.PasteboardType("org.nspasteboard.ConcealedType"))
    check(Clip.read(board) == nil, "passwords stay on this Mac")
    board.clearContents()
    board.writeObjects([URL(fileURLWithPath: "/tmp") as NSURL])
    check(Clip.read(board) == nil, "files are left alone")
    check((try? Clip.write(Data([1, 200, 0, 0, 0, 1]), board)) == nil, "a broken clipboard message is refused")
    check((try? Reader(Data([9, 0, 0, 0, 1])).str()) == nil, "a message shorter than it claims is rejected")
    print(ok ? "SELF-TEST PASSED" : "SELF-TEST FAILED")
    return ok
}
