// `--capturetest desktops` : puts a small window of its own on a desktop that isn't showing and checks that its
// picture stays live.
import AppKit
import CoreMedia
@preconcurrency import ScreenCaptureKit

private final class Blink: NSView {
    var on = false
    override func draw(_ r: NSRect) {
        NSColor(white: on ? 1 : 0, alpha: 1).setFill()
        bounds.fill()
    }
}
private final class Counter: NSObject, SCStreamOutput, @unchecked Sendable {
    var frames = 0, changes = 0, last = -1
    func stream(_ s: SCStream, didOutputSampleBuffer b: CMSampleBuffer, of type: SCStreamOutputType) {
        guard let im = CMSampleBufferGetImageBuffer(b),
            let i =
                (CMSampleBufferGetSampleAttachmentsArray(b, createIfNecessary: false) as? [[SCStreamFrameInfo: Any]])?
                .first, i[.status] as? Int == SCFrameStatus.complete.rawValue
        else { return }
        CVPixelBufferLockBaseAddress(im, .readOnly)
        defer { CVPixelBufferUnlockBaseAddress(im, .readOnly) }
        let v =
            Int(
                CVPixelBufferGetBaseAddressOfPlane(im, 0)!.assumingMemoryBound(to: UInt8.self)[
                    CVPixelBufferGetBytesPerRowOfPlane(im, 0) * 50 + 50]) > 128 ? 1 : 0
        frames += 1
        if v != last {
            changes += 1
            last = v
        }
    }
}
@_silgen_name("_AXUIElementCreateWithRemoteToken") private func remoteElement(_ d: CFData) -> Unmanaged<AXUIElement>?

@MainActor func runDesktopTest() async -> String {
    var o = ""
    let all = Desktops.list()
    o += "desktops: \(all.map { "\($0.id)\($0.showing ? "*" : "")" }.joined(separator: " "))\n"
    guard let other = all.first(where: { !$0.showing && !$0.fullScreen }) else { return o + "only one desktop\n" }
    let w = NSWindow(
        contentRect: NSRect(x: 80, y: 80, width: 300, height: 200), styleMask: [.titled], backing: .buffered,
        defer: false)
    w.isReleasedWhenClosed = false
    let v = Blink()
    w.contentView = v
    w.title = "Porthole test"
    let id = CGWindowID(w.windowNumber)
    w.orderBack(nil)
    try? await Task.sleep(nanoseconds: 200_000_000)
    let t = Timer.scheduledTimer(withTimeInterval: 0.1, repeats: true) { _ in
        MainActor.assumeIsolated {
            v.on.toggle()
            v.needsDisplay = true
        }
    }
    defer {
        t.invalidate()
        w.close()
    }
    do {
        func watch(_ label: String) async throws {
            guard
                let me = try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: false).windows
                    .first(where: { $0.windowID == id })
            else {
                o += "FAIL  \(label): not found\n"
                return
            }
            let c = Counter(),
                s = SCStream(
                    filter: SCContentFilter(desktopIndependentWindow: me),
                    configuration: WindowStream.configuration(
                        Picture(points: me.frame.size, scale: 1, native: 1), points: me.frame.size, native: 1, fps: 60),
                    delegate: nil)
            try s.addStreamOutput(c, type: .screen, sampleHandlerQueue: DispatchQueue(label: "count"))
            try await s.startCapture()
            try await Task.sleep(nanoseconds: 1_500_000_000)
            try await s.stopCapture()
            o +=
                "\(c.changes > 8 ? "ok   " : "FAIL ") \(label): \(c.frames) pictures, \(c.changes) changes in 1.5 s, on desktops \(Desktops.of(id))\n"
        }
        try await watch("on the showing desktop")
        Desktops.move(id, to: other.id)
        try await Task.sleep(nanoseconds: 300_000_000)
        try await watch("on a hidden desktop")
    } catch { o += "FAIL  \(error.localizedDescription)\n" }
    // How many windows on hidden desktops can be reached, and how long finding them takes. Counts only.
    let showing = Set(all.filter { $0.showing }.map { $0.id })
    var byPid: [pid_t: Set<CGWindowID>] = [:]
    for d in CGWindowListCopyWindowInfo([.optionAll, .excludeDesktopElements], kCGNullWindowID) as? [[String: Any]]
        ?? []
    {
        guard (d[kCGWindowLayer as String] as? Int) == 0, let p = d[kCGWindowOwnerPID as String] as? pid_t,
            let i = d[kCGWindowNumber as String] as? UInt32, p != getpid(),
            NSRunningApplication(processIdentifier: p)?.activationPolicy == .regular
        else { continue }
        let on = Desktops.of(i)
        if !on.isEmpty && showing.isDisjoint(with: on) { byPid[p, default: []].insert(i) }
    }
    for (p, ids) in byPid {
        let t0 = CACurrentMediaTime(),
            listed = Set(AX.elements(AX.app(p), kAXWindowsAttribute).compactMap { AX.windowID($0) }),
            t1 = CACurrentMediaTime()
        var got = Set<CGWindowID>(), highest = 0
        for n in 0..<1000 {
            var token = Data(count: 20)
            token.withUnsafeMutableBytes { b in
                b.storeBytes(of: p, toByteOffset: 0, as: Int32.self)
                b.storeBytes(of: Int32(0x636f636f), toByteOffset: 8, as: Int32.self)
                b.storeBytes(of: UInt64(n), toByteOffset: 12, as: UInt64.self)
            }
            guard let e = remoteElement(token as CFData)?.takeRetainedValue(),
                let sub = AX.string(e, kAXSubroleAttribute), let i = AX.windowID(e), ids.contains(i),
                sub.contains("Window") || sub.contains("Dialog")
            else { continue }
            got.insert(i)
            highest = n
            if got == ids { break }
        }
        o +=
            "\(NSRunningApplication(processIdentifier: p)?.bundleIdentifier ?? "?"): \(ids.count) on hidden desktops, \(listed.intersection(ids).count) in the app's list (\(Int((t1 - t0) * 1000)) ms), \(got.count) by number (up to \(highest), \(Int((CACurrentMediaTime() - t1) * 1000)) ms)\n"
    }
    return o
}
