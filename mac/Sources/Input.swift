// Turns the PC's mouse and keyboard messages into real Mac input. Needs the Accessibility permission.
import AppKit

final class InputController: @unchecked Sendable {
    // keeps clicks and keys in order
    let queue = DispatchQueue(label: "porthole.input", qos: .userInteractive)
    private let tracker: WindowTracker
    private let source = CGEventSource(stateID: .hidSystemState)
    private var typingIn: CGWindowID = 0  // the window known to have the keyboard
    private var keysDown = Set<CGKeyCode>(), buttonsDown = Set<UInt8>(), lastPoint = CGPoint.zero
    private let lock = NSLock()
    private var usedAt = Date.distantPast, wanted: CGWindowID = 0
    init(tracker: WindowTracker) { self.tracker = tracker }

    var recentlyUsed: Bool {
        lock.lock()
        defer { lock.unlock() }
        return Date().timeIntervalSince(usedAt) < 10
    }
    private func touch() {
        lock.lock()
        usedAt = Date()
        lock.unlock()
        tracker.stayAlert()
    }

    private func flags(_ m: Mods, own: CGEventFlags = []) -> CGEventFlags {
        var f = own.union(.maskNonCoalesced)
        if m.contains(.shift) { f.insert(.maskShift) }
        if m.contains(.control) { f.insert(.maskControl) }
        if m.contains(.option) { f.insert(.maskAlternate) }
        if m.contains(.command) { f.insert(.maskCommand) }
        if m.contains(.caps) { f.insert(.maskAlphaShift) }
        return f
    }
    private func point(_ wid: CGWindowID, _ x: CGFloat, _ y: CGFloat) -> CGPoint? {
        guard let w = tracker.info(wid) else { return nil }
        return CGPoint(
            x: w.frame.minX + min(max(x, 0), w.frame.width - 1), y: w.frame.minY + min(max(y, 0), w.frame.height - 1))
    }
    /// Takes the Mac to the desktop this window is on, if it isn't showing, and waits until the window has arrived.
    private func travel(_ wid: CGWindowID) -> Bool {
        if !Desktops.isAway(wid) { return true }
        tracker.bringToFront(wid)
        for _ in 0..<100 {
            usleep(15_000)
            if !Desktops.isAway(wid) && tracker.isOnScreen(wid) {
                tracker.desktopSwitched()
                return true
            }
        }
        return false
    }
    /// Another Mac window may be covering this one. Bring it forward and wait briefly, so the click cannot land on
    /// the wrong app.
    private func reach(_ wid: CGWindowID, at p: CGPoint) -> Bool {
        if tracker.isOnTop(wid, at: p) { return true }
        if tracker.info(wid)?.kind == 2 || !travel(wid) { return false }
        tracker.bringToFront(wid)
        for _ in 0..<20 {
            if tracker.isOnTop(wid, at: p) { return true }
            usleep(15_000)
        }
        return false
    }

    /// When several windows ask in a row, only the last one counts: they may be on different desktops, and the Mac
    /// would slide back and forth.
    func focus(_ wid: CGWindowID) {
        lock.lock()
        wanted = wid
        lock.unlock()
        queue.async {
            self.lock.lock()
            let skip = self.wanted != wid
            self.lock.unlock()
            if !skip {
                self.touch()
                self.typingIn = 0
                if self.tracker.info(wid) == nil { self.tracker.reveal(wid) } else { self.tracker.bringToFront(wid) }
            }
        }
    }

    func mouse(
        wid: CGWindowID, kind: UInt8, button: UInt8, clicks: UInt8, held: UInt8, x: CGFloat, y: CGFloat, mods: Mods
    ) {
        guard let p = point(wid, x, y), button < 3 else { return }
        touch()
        let type: CGEventType, b: CGMouseButton = button == 0 ? .left : button == 1 ? .right : .center
        switch kind {
        case 1:
            guard reach(wid, at: p) else { return }
            buttonsDown.insert(button)
            typingIn = 0
            type = button == 0 ? .leftMouseDown : button == 1 ? .rightMouseDown : .otherMouseDown
        case 2:
            guard buttonsDown.remove(button) != nil else { return }
            type = button == 0 ? .leftMouseUp : button == 1 ? .rightMouseUp : .otherMouseUp
        default:
            // do not hover over some other app
            if buttonsDown.isEmpty && !tracker.isOnTop(wid, at: p) { return }
            type =
                buttonsDown.contains(0)
                ? .leftMouseDragged
                : buttonsDown.contains(1)
                    ? .rightMouseDragged : buttonsDown.contains(2) ? .otherMouseDragged : .mouseMoved
        }
        let moveButton: CGMouseButton =
            buttonsDown.contains(0)
            ? .left : buttonsDown.contains(1) ? .right : buttonsDown.contains(2) ? .center : .left
        guard
            let e = CGEvent(
                mouseEventSource: source, mouseType: type, mouseCursorPosition: p,
                mouseButton: kind == 0 ? moveButton : b)
        else { return }
        if kind != 0 { e.setIntegerValueField(.mouseEventClickState, value: Int64(max(1, clicks))) }
        e.flags = flags(mods)
        e.post(tap: .cghidEventTap)
        lastPoint = p
        if kind != 0 { tracker.clicked() }
    }
    func scroll(wid: CGWindowID, x: CGFloat, y: CGFloat, dx: CGFloat, dy: CGFloat, mods: Mods) {
        guard let p = point(wid, x, y), reach(wid, at: p) else { return }
        touch()
        func pixels(_ v: CGFloat) -> Int32 { Int32(max(-4000, min(4000, v * 20))) }
        // Behave like a mouse plugged into this Mac: follow its "Natural scrolling" switch, so apps such as Mos
        // then adjust it the way they do for a real mouse.
        let natural = UserDefaults.standard.object(forKey: "com.apple.swipescrolldirection") as? Bool ?? true,
            way: CGFloat = natural ? -1 : 1
        guard
            let e = CGEvent(
                scrollWheelEvent2Source: source, units: .pixel, wheelCount: 2, wheel1: pixels(dy * way),
                wheel2: pixels(dx * way), wheel3: 0)
        else { return }
        e.location = p
        e.flags = flags(mods)
        e.post(tap: .cghidEventTap)
    }
    /// Brings the window to the front first. False if it's gone or its app doesn't come forward: what you type must
    /// never end up in another app.
    private func canType(_ wid: CGWindowID) -> Bool {
        guard let w = tracker.info(wid), travel(wid) else { return false }
        func front() -> Bool { NSWorkspace.shared.frontmostApplication?.processIdentifier == w.pid }
        if typingIn == wid && front() { return true }
        // The right app isn't enough, it may have several windows. A window with a sheet or dialog on it never
        // reports the keyboard as its own, so don't insist for long.
        if !front() || !tracker.hasKeyboard(wid, w.pid) { tracker.bringToFront(wid) }
        for n in 0..<40 {
            if front() && (n >= 20 || tracker.hasKeyboard(wid, w.pid)) {
                typingIn = wid
                return true
            }
            usleep(15_000)
        }
        return false
    }
    func key(wid: CGWindowID, hid: UInt16, down: Bool, mods: Mods) {
        guard let code = macKeyCodes[hid] else { return }
        touch()
        if down ? !canType(wid) : !keysDown.contains(code) { return }
        guard let e = CGEvent(keyboardEventSource: source, virtualKey: code, keyDown: down) else { return }
        if down && !keysDown.insert(code).inserted { e.setIntegerValueField(.keyboardEventAutorepeat, value: 1) }
        if !down { keysDown.remove(code) }
        // letting go without "fn", as macOS would otherwise go on believing it's held
        e.flags = flags(mods, own: down ? ownFlags(code) : ownFlags(code).subtracting(.maskSecondaryFn))
        e.post(tap: .cghidEventTap)
    }
    func text(wid: CGWindowID, _ s: String) {
        touch()
        guard canType(wid) else { return }
        for ch in s.prefix(2000) {
            let units = Array(String(ch).utf16)
            for down in [true, false] {
                guard let e = CGEvent(keyboardEventSource: source, virtualKey: 0, keyDown: down) else { continue }
                e.flags = []
                e.keyboardSetUnicodeString(stringLength: units.count, unicodeString: units)
                e.post(tap: .cghidEventTap)
            }
        }
    }
    /// Called when the PC disconnects, so nothing stays pressed.
    func releaseAll() {
        for k in keysDown {
            let e = CGEvent(keyboardEventSource: source, virtualKey: k, keyDown: false)
            e?.flags = []
            e?.post(tap: .cghidEventTap)
        }
        for b in buttonsDown {
            let e = CGEvent(
                mouseEventSource: source, mouseType: b == 0 ? .leftMouseUp : b == 1 ? .rightMouseUp : .otherMouseUp,
                mouseCursorPosition: lastPoint, mouseButton: b == 0 ? .left : b == 1 ? .right : .center)
            e?.post(tap: .cghidEventTap)
        }
        keysDown.removeAll()
        buttonsDown.removeAll()
    }
}
