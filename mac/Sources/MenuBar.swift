// The right-hand side of the Mac's menu bar, for the PC: what's in it, what each item looks like, and opening one.
// Also the battery and which app is in front.
import AppKit
import IOKit.ps
@preconcurrency import ScreenCaptureKit

/// `width` is in points, 0 if the item can't be seen in the bar right now. `press`: it opens something Porthole can
/// show.
struct BarItem: Equatable { var key: String, name: String, detail: String, app: String, press: Bool, width: CGFloat }
// minutes until empty or full, 0xFFFF if unknown
struct Power: Equatable { var percent: UInt8, charging: Bool, plugged: Bool, saving: Bool, minutes: UInt16 }

final class MenuBar: @unchecked Sendable {
    // the "app" that menu bar panels belong to, as far as the PC knows
    static let app = "porthole.menubar"
    /// Tests only: takes the picture the way older versions of macOS need.
    static let testLoose = CommandLine.arguments.contains("loose")
    static let items: UInt8 = 1, front: UInt8 = 2, power: UInt8 = 4  // what the PC wants to be told about
    var onItems: (([BarItem], CGFloat) -> Void)?, onPicture: ((String, Data) -> Void)?, onPower: ((Power?) -> Void)?,
        onFront: ((String, String) -> Void)?

    // acts: opening and closing, in order
    private let queue = DispatchQueue(label: "porthole.menubar", qos: .utility),
        acts = DispatchQueue(label: "porthole.menubar.acts", qos: .userInteractive)
    private let lock = NSLock()
    private var handles: [String: (element: AXUIElement, pid: pid_t, frame: CGRect)] = [:]
    private var opened: String?  // only touched on `acts`
    private var want: UInt8 = 0, timer: DispatchSourceTimer?, looking = false, observer: NSObjectProtocol?
    private var owners: [pid_t] = [], askedAll = 0.0, readAt = 0.0, hurry = 0.0
    private var sent: [BarItem]?, frames: [String: CGRect] = [:], pictures: [String: Data] = [:], lastBar: Data?,
        filter: Source?, filterAt = 0.0
    /// How to take the bar's picture. `part` is set when it's a piece of the whole screen.
    private struct Source { let content: SCContentFilter, place: CGRect, scale: CGFloat, part: CGRect? }
    private var toldPower: Power??, toldFront = ""

    // MARK: what the PC wants

    func watch(_ what: UInt8) {
        queue.async { [weak self] in
            guard let self = self else { return }
            let new = what & ~self.want
            self.want = what
            if new & MenuBar.items != 0 {
                self.sent = nil
                self.pictures = [:]
                self.lastBar = nil
                self.askedAll = 0
            }
            if new & MenuBar.power != 0 { self.toldPower = nil }
            if new & MenuBar.front != 0 { self.toldFront = "" }
            if what == 0 {
                self.timer?.cancel()
                self.timer = nil
                self.lastBar = nil
                self.filter = nil
                return
            }
            if self.timer == nil {
                let t = DispatchSource.makeTimerSource(queue: self.queue)
                t.setEventHandler { [weak self] in self?.tick() }
                t.schedule(deadline: .now())
                t.resume()
                self.timer = t
            } else if new != 0 {
                self.timer?.schedule(deadline: .now())
            }
        }
        DispatchQueue.main.async { [weak self] in
            guard let self = self else { return }
            if what & MenuBar.front != 0 && self.observer == nil {
                self.observer = NSWorkspace.shared.notificationCenter.addObserver(
                    forName: NSWorkspace.didActivateApplicationNotification, object: nil, queue: .main
                ) { [weak self] _ in self?.queue.async { self?.tellFront() } }
            } else if what & MenuBar.front == 0, let o = self.observer {
                NSWorkspace.shared.notificationCenter.removeObserver(o)
                self.observer = nil
            }
        }
    }
    func stop() {
        queue.async {
            self.onItems = nil
            self.onPicture = nil
            self.onPower = nil
            self.onFront = nil
        }
        watch(0)
    }

    private func tick() {
        let now = CACurrentMediaTime()
        if want & MenuBar.power != 0 {
            let p = MenuBar.readPower()
            if toldPower == nil || toldPower! != p {
                toldPower = .some(p)
                onPower?(p)
            }
        }
        if want & MenuBar.front != 0 { tellFront() }
        timer?.schedule(deadline: .now() + (now < hurry ? 0.4 : 2), leeway: .milliseconds(200))
        if want & MenuBar.items == 0 || looking { return }
        looking = true
        Task {
            var bar = await self.capture()
            let again = self.queue.sync { () -> Bool in self.refresh(bar?.0) }
            // things have moved: a picture that goes with the new places
            if again { bar = await self.capture() }
            self.queue.async {
                self.looking = false
                if let b = bar { self.cut(b.1, b.2, b.3) }
            }
        }
    }
    private func tellFront() {
        guard want & MenuBar.front != 0, let a = NSWorkspace.shared.frontmostApplication,
            a.activationPolicy == .regular, let id = a.bundleIdentifier, id != toldFront,
            id != Bundle.main.bundleIdentifier
        else { return }
        toldFront = id
        onFront?(id, a.localizedName ?? id)
    }

    // MARK: battery

    static func readPower() -> Power? {
        guard let info = IOPSCopyPowerSourcesInfo()?.takeRetainedValue(),
            let list = IOPSCopyPowerSourcesList(info)?.takeRetainedValue() as? [CFTypeRef]
        else { return nil }
        for s in list {
            guard let d = IOPSGetPowerSourceDescription(info, s)?.takeUnretainedValue() as? [String: Any],
                d[kIOPSTypeKey] as? String == kIOPSInternalBatteryType, let now = d[kIOPSCurrentCapacityKey] as? Int,
                let top = d[kIOPSMaxCapacityKey] as? Int, top > 0
            else { continue }
            let charging = d[kIOPSIsChargingKey] as? Bool ?? false,
                left = d[charging ? kIOPSTimeToFullChargeKey : kIOPSTimeToEmptyKey] as? Int ?? -1
            return Power(
                percent: UInt8(min(100, max(0, now * 100 / top))), charging: charging,
                plugged: d[kIOPSPowerSourceStateKey] as? String == kIOPSACPowerValue,
                saving: ProcessInfo.processInfo.isLowPowerModeEnabled,
                minutes: left > 0 && left < 0xFFFF ? UInt16(left) : 0xFFFF)
        }
        return nil
    }

    // MARK: the items

    /// Reads the items again if the bar looks different or it's been a while. True if any of them moved.
    private func refresh(_ picture: Data?) -> Bool {
        let now = CACurrentMediaTime(), changed = picture != nil && picture != lastBar
        if let p = picture { lastBar = p }
        if !changed && sent != nil && now - readAt < 20 { return false }
        readAt = now
        let me = getpid()
        // asking every app takes a moment, and few of them have a menu bar item
        if now - askedAll > 120 || sent == nil {
            askedAll = now
            let all = NSWorkspace.shared.runningApplications.filter {
                !$0.isTerminated && $0.processIdentifier != me && $0.processIdentifier > 0
            }.map { $0.processIdentifier }
            let found = NSMutableIndexSet(), l = NSLock()
            // side by side, as one that doesn't answer takes half a second
            DispatchQueue.concurrentPerform(iterations: all.count) { n in
                if AX.element(AX.app(all[n]), "AXExtrasMenuBar") != nil {
                    l.lock()
                    found.add(n)
                    l.unlock()
                }
            }
            owners = all.enumerated().filter { found.contains($0.offset) }.map { $0.element }
        }
        var list: [BarItem] = [], new: [String: (element: AXUIElement, pid: pid_t, frame: CGRect)] = [:],
            seen: [String: Int] = [:]
        var screens = [CGDirectDisplayID](repeating: 0, count: 16), count: UInt32 = 0
        CGGetActiveDisplayList(16, &screens, &count)
        let bars = screens.prefix(Int(count)).map { d -> CGRect in
            let b = CGDisplayBounds(d)
            return CGRect(x: b.minX, y: b.minY, width: b.width, height: 60)
        }
        for pid in owners {
            guard let bar = AX.element(AX.app(pid), "AXExtrasMenuBar"),
                let app = NSRunningApplication(processIdentifier: pid)
            else { continue }
            for e in MenuBar.extras(bar) {
                let frame = MenuBar.frame(e)
                var i = MenuBar.item(
                    id: AX.string(e, kAXIdentifierAttribute) ?? "", about: AX.string(e, kAXDescriptionAttribute) ?? "",
                    value: AX.string(e, kAXValueAttribute) ?? "", title: AX.string(e, kAXTitleAttribute) ?? "",
                    app: app.bundleIdentifier ?? "", appName: app.localizedName ?? "")
                let n = seen[i.key, default: 0]
                seen[i.key] = n + 1
                if n > 0 {
                    i.key += "#\(n + 1)"
                    i.name += " \(n + 1)"
                }
                i.width = bars.contains { $0.contains(CGPoint(x: frame.midX, y: frame.midY)) } ? frame.width : 0
                new[i.key] = (e, pid, frame)
                list.append(i)
            }
        }
        list.sort { (new[$0.key]!.frame.minX, $0.key) < (new[$1.key]!.frame.minX, $1.key) }
        lock.lock()
        handles = new
        lock.unlock()
        let places = new.mapValues { $0.frame }, moved = places != frames
        frames = places
        for k in pictures.keys where new[k] == nil { pictures[k] = nil }
        if list != sent {
            sent = list
            onItems?(list, filter?.place.height ?? 24)
        }
        return moved && changed
    }
    /// What the PC calls an item. Apple's have a fixed identifier; others are known by their app.
    static func item(id: String, about: String, value: String, title: String, app: String, appName: String) -> BarItem {
        // a lone number is a switch's state, not something to read
        let worth = value.contains(where: { !$0.isNumber }) ? value : ""
        if id.isEmpty {
            let name = ["com.apple.TextInputMenuAgent": "Keyboard language"][app] ?? (appName.isEmpty ? app : appName),
                more = [title, about, worth].filter { !$0.isEmpty && $0 != name }
            return BarItem(key: app, name: name, detail: more.joined(separator: ", "), app: app, press: true, width: 0)
        }
        // "Wi-Fi, connected, 3 bars": the first part is its name, the rest changes
        let parts = about.components(separatedBy: ", "), name = parts[0].isEmpty ? id : parts[0]
        // some carry a number that is new each time, which would lose the PC's settings for them
        let key = id.replacingOccurrences(
            of: "-[0-9A-Fa-f]{8}(-[0-9A-Fa-f]{4}){3}-[0-9A-Fa-f]{12}$", with: "", options: .regularExpression)
        return BarItem(
            key: key, name: name, detail: (parts.dropFirst() + [worth]).filter { !$0.isEmpty }.joined(separator: ", "),
            app: app, press: id != "com.apple.menuextra.clock", width: 0)
    }
    private static func extras(_ e: AXUIElement, _ depth: Int = 0) -> [AXUIElement] {
        AX.elements(e, kAXChildrenAttribute).prefix(60).flatMap { c -> [AXUIElement] in
            let s = AX.string(c, kAXSubroleAttribute) ?? ""
            return s == "AXMenuExtra" || s == "AXLiveActivity"
                ? [c] : depth < 2 && AX.string(c, kAXRoleAttribute) != kAXMenuRole ? extras(c, depth + 1) : []
        }
    }
    private static func frame(_ e: AXUIElement) -> CGRect {
        var p = CGPoint.zero, s = CGSize.zero
        guard let a = AX.value(e, kAXPositionAttribute), let b = AX.value(e, kAXSizeAttribute),
            CFGetTypeID(a) == AXValueGetTypeID(), CFGetTypeID(b) == AXValueGetTypeID()
        else { return .zero }
        AXValueGetValue(a as! AXValue, .cgPoint, &p)
        AXValueGetValue(b as! AXValue, .cgSize, &s)
        return CGRect(origin: p, size: s)
    }

    // MARK: pictures

    /// The whole menu bar on a transparent background: its bytes to compare, the picture, where it is, and its
    /// pixels per point. Only the items are cut out and sent.
    private func capture() async -> (Data, CGImage, CGRect, CGFloat)? {
        var f = queue.sync { CACurrentMediaTime() - filterAt < 30 ? filter : nil }
        if f == nil {
            guard let all = try? await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: true)
            else { return nil }
            // it belongs to macOS itself rather than to an app; with several screens there are several
            let bars = all.windows.filter {
                $0.windowLayer == 24 && ($0.owningApplication?.bundleIdentifier ?? "").isEmpty && $0.frame.height >= 20
                    && $0.frame.height <= 60 && $0.frame.width > 400
            }
            let at = queue.sync { Array(frames.values) }
            guard
                let w = bars.max(by: { a, b in
                    at.filter { a.frame.contains($0) }.count < at.filter { b.frame.contains($0) }.count
                })
            else { return nil }
            // Before macOS 27 the items aren't part of the bar: each is a small window of its own on top of it.
            var loose = all.windows.filter {
                $0.windowLayer == 25 && $0.frame.height <= 60 && w.frame.intersects($0.frame)
            }
            if MenuBar.testLoose { loose = [w] }
            if !loose.isEmpty, let screen = all.displays.first(where: { $0.frame.intersects(w.frame) }) {
                let c = SCContentFilter(display: screen, including: loose)
                f = Source(
                    content: c, place: w.frame, scale: CGFloat(c.pointPixelScale),
                    part: w.frame.offsetBy(dx: -screen.frame.minX, dy: -screen.frame.minY))
            } else {
                let c = SCContentFilter(desktopIndependentWindow: w)
                f = Source(content: c, place: w.frame, scale: CGFloat(c.pointPixelScale), part: nil)
            }
            queue.sync {
                filter = f
                filterAt = CACurrentMediaTime()
            }
        }
        guard let source = f else { return nil }
        let place = source.place, d = source.scale
        let k = SCStreamConfiguration()
        k.width = Int(place.width * d)
        k.height = Int(place.height * d)
        k.pixelFormat = kCVPixelFormatType_32BGRA
        k.colorSpaceName = CGColorSpace.sRGB
        k.showsCursor = false
        k.shouldBeOpaque = false
        k.ignoreShadowsSingleWindow = true
        if let part = source.part { k.sourceRect = part }
        guard let i = try? await SCScreenshotManager.captureImage(contentFilter: source.content, configuration: k),
            let bytes = i.dataProvider?.data as Data?
        else {
            queue.sync { filter = nil }
            return nil
        }
        return (bytes, i, place, d)
    }
    private func cut(_ bar: CGImage, _ place: CGRect, _ d: CGFloat) {
        for (key, f) in frames where place.contains(CGPoint(x: f.midX, y: f.midY)) {
            let r = CGRect(x: (f.minX - place.minX) * d, y: 0, width: f.width * d, height: place.height * d).integral
            guard r.width >= 4, r.width <= 1200, let part = bar.cropping(to: r), let png = MenuBar.png(part),
                pictures[key] != png
            else { continue }
            pictures[key] = png
            onPicture?(key, png)
        }
    }
    /// nil if there is nothing to see, as when an app in full screen covers the menu bar: then the PC keeps the
    /// picture it has.
    static func png(_ i: CGImage) -> Data? {
        var px = [UInt8](repeating: 0, count: i.width * i.height * 4)
        guard
            let c = CGContext(
                data: &px, width: i.width, height: i.height, bitsPerComponent: 8, bytesPerRow: i.width * 4,
                space: CGColorSpace(name: CGColorSpace.sRGB)!, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)
        else { return nil }
        c.draw(i, in: CGRect(x: 0, y: 0, width: i.width, height: i.height))
        var seen = false
        for n in stride(from: 3, to: px.count, by: 4) where px[n] > 60 {
            seen = true
            break
        }
        return seen ? NSBitmapImageRep(cgImage: i).representation(using: .png, properties: [:]) : nil
    }

    // MARK: opening

    /// Opens an item, as a click on it would. The tracker shows the PC whatever that opens.
    func press(_ key: String, right: Bool, _ tracker: WindowTracker) {
        acts.async {
            self.shut(tracker)
            self.lock.lock()
            let h = self.handles[key]
            self.lock.unlock()
            guard let h = h else { return }
            var pids: Set<pid_t> = [h.pid]
            if NSRunningApplication(processIdentifier: h.pid)?.bundleIdentifier?.hasPrefix("com.apple.") == true {
                // these two share the work
                for id in ["com.apple.controlcenter", "com.apple.MenuBarAgent"] {
                    for a in NSRunningApplication.runningApplications(withBundleIdentifier: id) {
                        pids.insert(a.processIdentifier)
                    }
                }
            }
            tracker.expectPanel(from: pids)
            self.opened = key
            if right {
                let p = CGPoint(x: h.frame.midX, y: h.frame.midY)
                for t in [CGEventType.rightMouseDown, .rightMouseUp] {
                    let e = CGEvent(mouseEventSource: nil, mouseType: t, mouseCursorPosition: p, mouseButton: .right)
                    e?.flags = []
                    e?.post(tap: .cghidEventTap)
                    usleep(30_000)
                }
            } else {
                // an app showing its menu doesn't answer until the menu closes, so don't wait for it
                DispatchQueue.global(qos: .userInteractive).async {
                    AXUIElementPerformAction(h.element, kAXPressAction as CFString)
                }
            }
            // a click often changes the item itself
            self.queue.async {
                self.hurry = CACurrentMediaTime() + 4
                self.timer?.schedule(deadline: .now() + 0.3)
            }
        }
    }
    /// Closes whatever `press` opened, if it's still there.
    func close(_ tracker: WindowTracker) {
        acts.async { self.shut(tracker) }
    }
    private func shut(_ tracker: WindowTracker) {
        guard let key = opened else { return }
        opened = nil
        lock.lock()
        let h = handles[key]
        lock.unlock()
        // closed again before it had opened
        for _ in 0..<40 where !tracker.panelIsOpen && tracker.panelIsComing { usleep(20_000) }
        guard let h = h, tracker.panelIsOpen else { return }
        let menu = AX.elements(h.element, kAXChildrenAttribute).first { AX.string($0, kAXRoleAttribute) == kAXMenuRole }
        if let m = menu { AXUIElementPerformAction(m, kAXCancelAction as CFString) } else { AX.press(h.element) }
        for _ in 0..<30 {
            if !tracker.panelIsOpen { return }
            usleep(20_000)
        }
        // Escape
        if tracker.panelIsOpen {
            for d in [true, false] {
                let k = CGEvent(keyboardEventSource: nil, virtualKey: 0x35, keyDown: d)
                k?.flags = []
                k?.post(tap: .cghidEventTap)
            }
        }
    }
}
