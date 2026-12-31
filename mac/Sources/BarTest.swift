// `--capturetest bar` : reads the menu bar as the PC would get it. Looks only; `keep` also saves the pictures.
// `--capturetest barpress` : opens Control Centre, the battery and one app's menu, checks what the PC would be
// shown, and closes them again. `keep` saves how they look.
import AppKit
@preconcurrency import ScreenCaptureKit

private final class Got: @unchecked Sendable {
    private let lock = NSLock()
    private var list: [BarItem] = [], pics: [String: Data] = [:], pow: Power??, app = "", wins: [WindowInfo] = [],
        lost: [CGWindowID] = [], ends = 0, height: CGFloat = 0
    func with<T>(_ f: (Got) -> T) -> T {
        lock.lock()
        defer { lock.unlock() }
        return f(self)
    }
    func attach(_ b: MenuBar, _ t: WindowTracker) {
        b.onItems = { l, h in
            self.with {
                $0.list = l
                $0.height = h
            }
        }
        b.onPicture = { k, p in self.with { $0.pics[k] = p } }
        b.onPower = { p in self.with { $0.pow = .some(p) } }
        b.onFront = { i, _ in self.with { $0.app = i } }
        t.onOpen = { w in self.with { $0.wins.append(w) } }
        t.onUpdate = { _, w in
            self.with { if let n = $0.wins.firstIndex(where: { $0.wid == w.wid }) { $0.wins[n] = w } }
        }
        t.onGone = { w in self.with { $0.lost.append(w) } }
        t.onPanelGone = { self.with { $0.ends += 1 } }
    }
    var items: [BarItem] { with { $0.list } }
    var pictures: [String: Data] { with { $0.pics } }
    var power: Power?? { with { $0.pow } }
    var front: String { with { $0.app } }
    var windows: [WindowInfo] { with { $0.wins } }
    var gone: [CGWindowID] { with { $0.lost } }
    var ended: Int { with { $0.ends } }
    var barHeight: CGFloat { with { $0.height } }
}
private func wait(_ ms: UInt64) async { try? await Task.sleep(nanoseconds: ms * 1_000_000) }

func runBarTest(press: Bool) async -> String {
    var o = ""
    let bar = MenuBar(), tracker = WindowTracker(), got = Got(), start = Date()
    got.attach(bar, tracker)
    func check(_ ok: Bool, _ s: String) { o += "\(ok ? "ok   " : "FAIL ") \(s)\n" }
    if press { tracker.start() }
    bar.watch(7)
    defer {
        bar.stop()
        tracker.stop()
    }
    for _ in 0..<160 {
        if !got.items.isEmpty && got.pictures.count >= got.items.filter({ $0.width > 0 }).count { break }
        await wait(50)
    }
    let items = got.items
    check(
        !items.isEmpty && got.pictures.count > 0,
        "\(items.count) items and \(got.pictures.count) pictures in \(String(format: "%.1f", Date().timeIntervalSince(start))) s, bar height \(got.barHeight)"
    )
    check(got.power != nil, "battery: \(got.power.flatMap { $0 }.map { "\($0)" } ?? "none")")
    o += "      in front: \(got.front)\n"
    if !press {
        for i in items {
            o +=
                "      \(i.key) | \(i.name) | \(i.detail) | \(i.app) | \(i.press ? "opens" : "-") | \(Int(i.width)) wide | picture \(got.pictures[i.key].flatMap { NSBitmapImageRep(data: $0) }.map { "\($0.pixelsWide)x\($0.pixelsHigh)" } ?? "none")\n"
        }
        if CommandLine.arguments.contains("keep") {
            let d = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
                .appendingPathComponent("Porthole/bar-test")
            try? FileManager.default.createDirectory(at: d, withIntermediateDirectories: true)
            for (k, p) in got.pictures {
                try? p.write(to: d.appendingPathComponent(k.replacingOccurrences(of: "/", with: "_") + ".png"))
            }
        }
        var r0 = rusage()
        getrusage(RUSAGE_SELF, &r0)
        await wait(8000)
        var r1 = rusage()
        getrusage(RUSAGE_SELF, &r1)
        func cpu(_ r: rusage) -> Double {
            Double(r.ru_utime.tv_sec + r.ru_stime.tv_sec) + Double(r.ru_utime.tv_usec + r.ru_stime.tv_usec) / 1e6
        }
        o += "      watching it takes \(String(format: "%.1f", (cpu(r1) - cpu(r0)) / 8 * 100))% of a core\n"
        return o
    }
    let front = NSWorkspace.shared.frontmostApplication?.processIdentifier
    for key in [
        "com.apple.menuextra.controlcenter", "com.apple.menuextra.battery",
        items.first { $0.width > 0 && !$0.key.hasPrefix("com.apple.") && $0.key.contains(".") }?.key ?? "",
    ] where items.contains(where: { $0.key == key }) {
        let had = got.windows.count, ended = got.ended, t = Date()
        bar.press(key, right: false, tracker)
        for _ in 0..<80 {
            if got.windows.count > had { break }
            await wait(25)
        }
        guard got.windows.count > had else {
            check(false, "\(key) opened nothing")
            bar.close(tracker)
            continue
        }
        let ms = Int(Date().timeIntervalSince(t) * 1000)
        await wait(900)
        let w = got.windows[had]
        check(
            w.app == MenuBar.app && w.kind == 2 && w.parent == 0 && w.frame.width > 80 && w.frame.height > 40,
            "\(key) opened a panel of \(Int(w.frame.width))x\(Int(w.frame.height)) after \(ms) ms, corners \(Int(w.margins.radius)), \(w.margins.glass ? "loose tiles" : "solid")"
        )
        check(got.windows.count == had + 1, "and nothing else")
        check(tracker.isOnTop(w.wid, at: CGPoint(x: w.frame.midX, y: w.frame.midY)), "clicks would reach it")
        // exactly what the PC would be sent
        if CommandLine.arguments.contains("keep"), let h = tracker.handle(w.wid) {
            let f = SCContentFilter(desktopIndependentWindow: h), d = CGFloat(f.pointPixelScale)
            var p = Picture(points: w.frame.size, scale: 1, native: d)
            p.from = CGPoint(x: w.margins.left, y: w.margins.top)
            p.cut = true
            p.clear = w.margins.glass
            let c = WindowStream.configuration(p, points: w.frame.size, native: d, fps: 60)
            c.pixelFormat = kCVPixelFormatType_32BGRA
            if let i = try? await SCScreenshotManager.captureImage(contentFilter: f, configuration: c),
                let png = NSBitmapImageRep(cgImage: i).representation(using: .png, properties: [:])
            {
                let dir = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
                    .appendingPathComponent("Porthole/bar-test")
                try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
                try? png.write(to: dir.appendingPathComponent("panel\(had).png"))
            }
        }
        bar.close(tracker)
        for _ in 0..<60 {
            if got.gone.contains(w.wid) { break }
            await wait(25)
        }
        check(got.gone.contains(w.wid) && got.ended == ended + 1 && !tracker.panelIsOpen, "and it closes again")
        await wait(300)
    }
    check(NSWorkspace.shared.frontmostApplication?.processIdentifier == front, "the app in front is still in front")
    return o
}
