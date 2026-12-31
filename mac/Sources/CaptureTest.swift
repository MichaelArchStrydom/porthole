// `open -n Porthole.app --args --capturetest` : shows a striped window of its own for a moment, captures it exactly
// as a real
// window would be, and writes how sharp it came out to ~/Library/Application Support/Porthole/capture-test.txt.
// It never captures any other app and saves numbers only, so nothing can use it to look at your screen.
import AppKit
@preconcurrency import ScreenCaptureKit

private final class Stripes: NSView {
    // stripes one point wide instead of one pixel: on a Retina screen these stay sharp only if halving is exact
    var wide = false
    override func draw(_ r: NSRect) {
        NSColor.white.setFill()
        bounds.fill()
        let px = wide ? 1 : 1 / (window?.backingScaleFactor ?? 1)
        NSColor.black.setFill()
        var x: CGFloat = 0
        while x < bounds.width {
            NSRect(x: x, y: 0, width: px, height: bounds.height).fill()
            x += px * 2
        }
    }
}

@MainActor func runCaptureTest() async -> String {
    guard CGPreflightScreenCaptureAccess() else { return "FAIL  no Screen Recording permission\n" }
    let halver = Halver()
    var out = "accessibility \(AXIsProcessTrusted() ? "yes" : "no")\n"
    for size in [CGSize(width: 331, height: 203), CGSize(width: 332, height: 204), CGSize(width: 1231, height: 803)] {
        let w = NSWindow(
            contentRect: NSRect(origin: CGPoint(x: 60, y: 60), size: size), styleMask: .borderless, backing: .buffered,
            defer: false)
        w.isReleasedWhenClosed = false
        w.colorSpace = .sRGB
        let stripes = Stripes()
        w.contentView = stripes
        w.hasShadow = true
        w.orderFrontRegardless()
        try? await Task.sleep(nanoseconds: 400_000_000)
        do {
            let all = try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: true)
            guard let me = all.windows.first(where: { $0.windowID == CGWindowID(w.windowNumber) }) else {
                out += "FAIL  own window not found\n"
                continue
            }
            let filter = SCContentFilter(desktopIndependentWindow: me), native = CGFloat(filter.pointPixelScale)
            for scale in [native, 1.75, 1] as [CGFloat] {
                let p = Picture(points: me.frame.size, scale: scale, native: native)
                stripes.wide = p.half
                stripes.needsDisplay = true
                try await Task.sleep(nanoseconds: 200_000_000)
                let config = WindowStream.configuration(p, points: me.frame.size, native: native, fps: 60)
                let sample = try await SCScreenshotManager.captureSampleBuffer(
                    contentFilter: filter, configuration: config)
                guard let raw = CMSampleBufferGetImageBuffer(sample) else {
                    out += "FAIL  no picture\n"
                    continue
                }
                let t = CACurrentMediaTime()
                guard let image = p.half ? halver.half(raw) : raw else {
                    out += "FAIL  halving\n"
                    continue
                }
                let ms = (CACurrentMediaTime() - t) * 1000
                CVPixelBufferLockBaseAddress(image, .readOnly)
                let base = CVPixelBufferGetBaseAddressOfPlane(image, 0)!.assumingMemoryBound(to: UInt8.self),
                    row = CVPixelBufferGetBytesPerRowOfPlane(image, 0)
                var sharp = 0, total = 0
                for y in 0..<Int(p.shown.height) {
                    for x in 0..<Int(p.shown.width) {
                        let v = base[y * row + x]
                        total += 1
                        if x & 1 == 0 ? v < 28 : v > 223 { sharp += 1 }
                    }
                }
                CVPixelBufferUnlockBaseAddress(image, .readOnly)
                let percent = 100 * Double(sharp) / Double(max(1, total))
                out +=
                    "\(percent > 99.5 ? "ok   " : "FAIL ") \(Int(size.width))x\(Int(size.height)) mac density \(native), pc \(scale): shows \(Int(p.shown.width))x\(Int(p.shown.height)) in \(CVPixelBufferGetWidth(image))x\(CVPixelBufferGetHeight(image)), \(String(format: "%.1f", percent))% sharp, halving \(String(format: "%.1f", ms)) ms\n"
            }
        } catch { out += "FAIL  \(error.localizedDescription)\n" }
        w.close()
    }
    return out
}

private final class Red: NSView {
    override func draw(_ r: NSRect) {
        NSColor(srgbRed: 1, green: 0, blue: 0, alpha: 1).setFill()
        bounds.fill()
    }
}
private struct MenuBox: @unchecked Sendable { let menu: NSMenu }

/// `--capturetest menu` : opens a real right-click menu over a red window for a moment. The menu's picture must be
/// the menu, and the window's picture must not have the menu in it.
@MainActor func runMenuTest() async -> String {
    let w = NSWindow(
        contentRect: NSRect(x: 80, y: 80, width: 700, height: 500), styleMask: [.titled], backing: .buffered,
        defer: false)
    w.isReleasedWhenClosed = false
    let red = Red()
    w.contentView = red
    NSApp.activate(ignoringOtherApps: true)
    w.makeKeyAndOrderFront(nil)
    let menu = NSMenu()
    menu.autoenablesItems = false
    for t in ["Cut", "Copy", "Paste", "Look Up", "Share"] {
        menu.addItem(withTitle: t, action: #selector(NSText.copy(_:)), keyEquivalent: "")
    }
    let box = MenuBox(menu: menu), main = CGWindowID(w.windowNumber)
    try? await Task.sleep(nanoseconds: 300_000_000)
    let job = Task.detached { () -> String in
        var o = "", menus = 0
        try? await Task.sleep(nanoseconds: 500_000_000)
        let mine =
            (CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID)
            as? [[String: Any]] ?? []).filter { ($0[kCGWindowOwnerPID as String] as? NSNumber)?.int32Value == getpid() }
            .compactMap { ($0[kCGWindowNumber as String] as? NSNumber)?.uint32Value }
        do {
            let all = try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: false)
            for id in mine where id != main {  // the visible part, cut out exactly
                guard let (m, me) = await Popup.measure(id) else {
                    o += "FAIL  menu could not be measured\n"
                    continue
                }
                let filter = SCContentFilter(desktopIndependentWindow: me), native = CGFloat(filter.pointPixelScale),
                    points = m.visible(me.frame).size
                var p = Picture(points: points, scale: native, native: native)
                p.from = CGPoint(x: m.left, y: m.top)
                p.cut = m != .zero
                let c = WindowStream.configuration(p, points: points, native: native, fps: 60)
                c.pixelFormat = kCVPixelFormatType_32BGRA
                c.shouldBeOpaque = false
                guard
                    let im = CMSampleBufferGetImageBuffer(
                        try await SCScreenshotManager.captureSampleBuffer(contentFilter: filter, configuration: c))
                else {
                    o += "FAIL  no picture\n"
                    continue
                }
                CVPixelBufferLockBaseAddress(im, .readOnly)
                defer { CVPixelBufferUnlockBaseAddress(im, .readOnly) }
                let left =
                    Popup.find(
                        CVPixelBufferGetBaseAddress(im)!.assumingMemoryBound(to: UInt8.self), Int(p.shown.width),
                        Int(p.shown.height), CVPixelBufferGetBytesPerRow(im)) ?? Margins(left: 999)
                let good =
                    m.left > 5 && left.left <= 1 && left.top <= 1 && left.right <= 1 && left.bottom <= 1 && m.radius > 4
                    && m.radius < 30
                o +=
                    "\(good ? "ok   " : "FAIL ") menu window \(Int(me.frame.width))x\(Int(me.frame.height)), visible part \(Int(points.width))x\(Int(points.height)), corner radius \(Int(m.radius)), left over after cutting: \(Int(left.left)) \(Int(left.top)) \(Int(left.right)) \(Int(left.bottom))\n"
            }
            for id in mine {
                guard let me = all.windows.first(where: { $0.windowID == id }) else { continue }
                let filter = SCContentFilter(desktopIndependentWindow: me), native = CGFloat(filter.pointPixelScale),
                    p = Picture(points: me.frame.size, scale: native, native: native)
                let sample = try await SCScreenshotManager.captureSampleBuffer(
                    contentFilter: filter,
                    configuration: WindowStream.configuration(p, points: me.frame.size, native: native, fps: 60))
                guard let im = CMSampleBufferGetImageBuffer(sample) else {
                    o += "FAIL  no picture\n"
                    continue
                }
                CVPixelBufferLockBaseAddress(im, .readOnly)
                defer { CVPixelBufferUnlockBaseAddress(im, .readOnly) }
                let cw = CVPixelBufferGetWidthOfPlane(im, 1), ch = CVPixelBufferGetHeightOfPlane(im, 1),
                    uv = CVPixelBufferGetBaseAddressOfPlane(im, 1)!.assumingMemoryBound(to: UInt8.self),
                    row = CVPixelBufferGetBytesPerRowOfPlane(im, 1)
                let top = id == main ? ch / 8 : 0  // below the title bar
                var reds = 0
                for y in top..<ch { for x in 0..<cw where uv[y * row + x * 2 + 1] > 200 { reds += 1 } }
                let share = 100 * Double(reds) / Double(max(1, (ch - top) * cw)),
                    good = id == main ? share > 98 : share < 5
                if id != main { menus += 1 }
                o +=
                    "\(good ? "ok   " : "FAIL ") \(id == main ? "window" : "menu") \(Int(me.frame.width))x\(Int(me.frame.height)): \(String(format: "%.1f", share))% of it is the red window\n"
            }
        } catch { o += "FAIL  \(error.localizedDescription)\n" }
        if menus == 0 { o += "FAIL  the menu was not open\n" }
        RunLoop.main.perform(inModes: [.common, .eventTracking]) {
            MainActor.assumeIsolated { box.menu.cancelTracking() }
        }
        CFRunLoopWakeUp(CFRunLoopGetMain())
        return o
    }
    menu.popUp(positioning: nil, at: NSPoint(x: 200, y: 300), in: red)
    let out = await job.value
    w.close()
    return out
}
