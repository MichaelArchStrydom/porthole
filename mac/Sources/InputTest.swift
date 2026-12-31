// `--capturetest input` : types into two text boxes and a web page of its own, through the same code that handles
// the PC's keys, and
// checks that every letter arrives. Takes over the Mac for about twenty seconds, and stops at once if another app
// comes to the front.
// `--capturetest letters` : which keys never arrive, and where in macOS they get lost (another program's shortcut
// can swallow a plain letter).
// `--capturetest travel` : types into a window of its own on a desktop that isn't showing. The Mac should go there
// first, and then back.
import AppKit

private let sample = "the quick brown fox jumps over a lazy dog eerie sleeves needed"
private func hid(_ c: Character) -> UInt16 { c == " " ? 0x2C : UInt16(c.asciiValue! - 97) + 4 }
private final class Reached { var keys = "" }
private final class Listed: @unchecked Sendable {
    private let lock = NSLock()
    private var now: [WindowItem] = []
    func set(_ l: [WindowItem]) {
        lock.lock()
        now = l
        lock.unlock()
    }
    func item(_ w: CGWindowID) -> WindowItem? {
        lock.lock()
        defer { lock.unlock() }
        return now.first { $0.wid == w }
    }
}
private func wait(_ ms: UInt64) async { try? await Task.sleep(nanoseconds: ms * 1_000_000) }

/// `--capturetest boxes [far]` : the windows being typed into. A program can't control its own windows, so they
/// need a process of their own. Each shows what it holds in its title.
@MainActor func runTypingBoxes(far: Bool, codes: Bool) async -> Never {
    NSApplication.shared.setActivationPolicy(.regular)
    // only for this test, so the app itself doesn't load it
    dlopen("/System/Library/Frameworks/WebKit.framework/WebKit", RTLD_NOW)
    // An Edit menu, as every real app has: macOS adds "Emoji & Symbols" to it, on Globe-E.
    let bar = NSMenu(), edit = NSMenuItem(title: "Edit", action: nil, keyEquivalent: ""),
        view = NSMenuItem(title: "View", action: nil, keyEquivalent: "")

    bar.addItem(NSMenuItem())
    bar.addItem(edit)
    bar.addItem(view)
    bar.items[0].submenu = NSMenu(title: "Boxes")
    edit.submenu = NSMenu(title: "Edit")
    view.submenu = NSMenu(title: "View")
    edit.submenu?.addItem(withTitle: "Copy", action: #selector(NSText.copy(_:)), keyEquivalent: "c")
    NSApp.mainMenu = bar
    let frame = NSRect(x: 0, y: 0, width: 400, height: 240),
        web = (NSClassFromString("WKWebView") as! NSView.Type).init(frame: frame)
    let views = [NSTextView(frame: frame), NSTextView(frame: frame), web]
    for case let b as NSTextView in views {
        b.isAutomaticTextReplacementEnabled = false
        b.isAutomaticSpellingCorrectionEnabled = false
        b.isAutomaticTextCompletionEnabled = false
        b.isAutomaticQuoteSubstitutionEnabled = false
    }
    _ = web.perform(
        NSSelectorFromString("loadHTMLString:baseURL:"),
        with:
            "<textarea autofocus autocorrect=off autocapitalize=off spellcheck=false rows=10 cols=40 oninput='document.title=this.value'></textarea>",
        with: nil)
    let windows = views.enumerated().map { (n, v) -> NSWindow in
        let w = NSWindow(
            contentRect: NSRect(x: 80 + CGFloat(n) * 420, y: 200, width: 400, height: 240),
            styleMask: [.titled, .resizable, .closable, .miniaturizable], backing: .buffered, defer: false)
        w.isReleasedWhenClosed = false
        w.contentView = v
        w.makeFirstResponder(v)
        w.title = "typing \(n)|"
        w.orderFront(nil)
        return w
    }
    // Key presses that reached this app, whether or not they turned into text.
    let reached = Reached()
    if codes {
        NSEvent.addLocalMonitorForEvents(matching: .keyDown) { e in
            reached.keys +=
                "\(e.keyCode)\(e.isARepeat ? "r" : "")\(e.characters == nil || e.characters == "" ? "-" : "") "
            return e
        }
    }
    await wait(300)
    if far, let d = Desktops.list().last(where: { !$0.showing && !$0.fullScreen }) {
        Desktops.move(CGWindowID(windows[1].windowNumber), to: d.id)
    }
    for _ in 0..<2400 {  // two minutes at most
        for (n, v) in views.enumerated() {
            let t =
                "typing \(n)|"
                + (codes && n == 1
                    ? reached.keys : (v as? NSTextView)?.string ?? v.value(forKey: "title") as? String ?? "")
            if windows[n].title != t { windows[n].title = t }
        }
        await wait(50)
    }
    exit(0)
}

@MainActor func runInputTest(travel: Bool, letters: Bool = false) async -> String {
    guard AXIsProcessTrusted() else { return "FAIL  no Accessibility permission\n" }
    var o = ""
    let home = Desktops.list().first { $0.showing }?.id ?? 0
    let c = NSWorkspace.OpenConfiguration()
    c.createsNewApplicationInstance = true
    c.arguments = ["--capturetest", "boxes"] + (travel ? ["far"] : letters ? ["codes"] : [])
    guard let boxes = try? await NSWorkspace.shared.openApplication(at: Bundle.main.bundleURL, configuration: c) else {
        return "FAIL  couldn't open the windows\n"
    }
    defer { boxes.terminate() }
    let tracker = WindowTracker(), input = InputController(tracker: tracker)
    let listed = Listed()
    tracker.listsItself = true
    tracker.onList = { listed.set($0) }
    tracker.start()
    tracker.track(Bundle.main.bundleIdentifier ?? "", everyDesktop: true)
    defer { tracker.stop() }
    func title(_ id: CGWindowID) -> String {
        (CGWindowListCopyWindowInfo([.optionIncludingWindow], id) as? [[String: Any]])?.first?[kCGWindowName as String]
            as? String ?? ""
    }
    var ids: [CGWindowID] = []
    for _ in 0..<80 {
        ids = (0..<3).compactMap { n in
            tracker.all().first { $0.pid == boxes.processIdentifier && $0.title.hasPrefix("typing \(n)|") }?.wid
        }
        if ids.count == 3 { break }
        await wait(50)
    }
    guard ids.count == 3 else { return "FAIL  the windows weren't found: \(ids.count) of 3\n" }
    await wait(travel ? 1200 : 300)
    func result(_ n: Int) -> String { String(title(ids[n]).dropFirst(9)) }
    var stopped = false
    /// held: how long each key stays down. gap: time from one key to the next; less than `held` means they overlap,
    /// as when typing fast.
    func type(_ text: String, _ n: Int, held: Int, gap: UInt64, focus: Bool = true) async {
        let id = ids[n]
        if focus {
            input.focus(id)
            for _ in 0..<60 {
                if NSWorkspace.shared.frontmostApplication?.processIdentifier == boxes.processIdentifier { break }
                await wait(25)
            }
        }
        for c in text {
            if stopped
                || (!travel && NSWorkspace.shared.frontmostApplication?.processIdentifier != boxes.processIdentifier)
            {
                stopped = true
                return
            }
            let k = hid(c)
            input.queue.async { input.key(wid: id, hid: k, down: true, mods: []) }
            input.queue.asyncAfter(deadline: .now() + .milliseconds(held)) {
                input.key(wid: id, hid: k, down: false, mods: [])
            }
            await wait(gap)
        }
        await wait(UInt64(held) + 300)
    }
    func compare(_ label: String, _ got: String, _ want: String) {
        var lost: [Character: Int] = [:]
        for x in want { lost[x, default: 0] += 1 }
        for x in got { lost[x, default: 0] -= 1 }
        o +=
            got == want
            ? "ok    \(label)\n"
            : "FAIL  \(label): got \(got.count) of \(want.count) letters, missing \(lost.filter { $0.value > 0 }.sorted { $0.key < $1.key }.map { "\($0.key)×\($0.value)" }.joined(separator: " ")): \(got)\n"
    }
    if letters {
        let abc = "abcdefghijklmnopqrstuvwxyz"
        var had = ""
        await type("", 0, held: 0, gap: 0)
        for (label, tap) in [
            ("as Porthole does it", nil), ("past programs that listen to the keyboard itself", .cgSessionEventTap),
            ("straight to the app in front", .cgAnnotatedSessionEventTap),
        ] as [(String, CGEventTapLocation?)] {
            for c in abc {
                guard NSWorkspace.shared.frontmostApplication?.processIdentifier == boxes.processIdentifier else {
                    return "STOPPED: another app came to the front\n" + o
                }
                for down in [true, false] {
                    if let tap = tap {
                        CGEvent(keyboardEventSource: nil, virtualKey: macKeyCodes[hid(c)]!, keyDown: down)?.post(
                            tap: tap)
                    } else {
                        let id = ids[0], k = hid(c)
                        input.queue.async { input.key(wid: id, hid: k, down: down, mods: []) }
                    }
                    await wait(20)
                }
            }
            await wait(300)
            let got = String(result(0).dropFirst(had.count))
            had = result(0)
            o +=
                "\(got == abc ? "ok   " : "FAIL ") \(label): \(got == abc ? "every letter arrived" : "missing \"\(abc.filter { !got.contains($0) })\", got \"\(got)\"")\n"
        }
        for (n, part) in result(1).split(separator: " ").map(String.init).chunked(26).enumerated() {
            o += "key presses that reached the app, round \(n + 1): \(part.joined(separator: " "))\n"
        }
        return o
    }
    if !travel {
        var had = ["", "", ""]
        for (label, held, gap) in [
            ("normal typing", 70, 95), ("fast typing with overlapping keys", 85, 45), ("quick taps", 12, 25),
        ] as [(String, Int, UInt64)] {
            // right arrow, End, F5: these used to spoil the letters after them
            for (n, place) in [(0, "text box"), (2, "web page")] {
                for k in [0x4F, 0x4D, 0x3E] as [UInt16] {
                    for d in [true, false] { input.queue.async { input.key(wid: ids[n], hid: k, down: d, mods: []) } }
                }
                await wait(150)
                await type(sample, n, held: held, gap: gap)
                if stopped { break }
                compare("\(place), \(label)", String(result(n).dropFirst(had[n].count)), sample)
                had[n] = result(n)
            }
        }
        let fn = CGEventSource.flagsState(.combinedSessionState).contains(.maskSecondaryFn)
        o += "\(fn ? "FAIL " : "ok   ") the Mac doesn't think the Globe key is held down\n"
        await type("first", 0, held: 40, gap: 50)
        await type("second", 1, held: 40, gap: 50, focus: false)
        if stopped { return "STOPPED: another app came to the front\n" + o }
        compare("changing window without a click: first window", String(result(0).dropFirst(had[0].count)), "first")
        compare("changing window without a click: second window", result(1), "second")
        // A minimised window picked from the list on the PC
        guard let e = tracker.element(ids[1]) else { return o + "FAIL  the second window's controls weren't found\n" }
        AX.set(e, kAXMinimizedAttribute, kCFBooleanTrue)
        for _ in 0..<100 {
            if listed.item(ids[1])?.minimised == true && !tracker.isOnScreen(ids[1]) { break }
            await wait(50)
        }
        guard AX.bool(e, kAXMinimizedAttribute), !tracker.isOnScreen(ids[1]) else {
            return o + "FAIL  the test couldn't minimise its window\n"
        }
        o += "\(listed.item(ids[1])?.minimised == true ? "ok   " : "FAIL ") a minimised window is listed as minimised\n"
        tracker.reveal(ids[1])
        let t = Date()
        for _ in 0..<60 {
            if listed.item(ids[1])?.minimised == false && tracker.isOnScreen(ids[1]) { break }
            await wait(50)
        }
        o +=
            "\(listed.item(ids[1])?.minimised == false && tracker.isOnScreen(ids[1]) ? "ok   " : "FAIL ") picking it brings it back (\(String(format: "%.1f", Date().timeIntervalSince(t))) s)\n"
        return o
    }
    guard Desktops.isAway(ids[1]), let there = Desktops.of(ids[1]).first else {
        return "FAIL  the window didn't get to another desktop\n"
    }
    o +=
        "\(tracker.element(ids[1]) != nil ? "ok   " : "FAIL ") its controls can be found while it's on a hidden desktop\n"
    let t = Date()
    await type("travel", 1, held: 40, gap: 50)
    for _ in 0..<40 {
        if result(1).count >= 6 { break }
        await wait(50)
    }
    o +=
        "\(Desktops.isShowing(there) ? "ok   " : "FAIL ") typing took the Mac to that desktop (\(String(format: "%.1f", Date().timeIntervalSince(t))) s altogether)\n"
    compare("everything typed arrived in that window", result(1), "travel")
    compare("and nothing in the one that was in front", result(0), "")
    o +=
        "\(tracker.info(ids[0]) != nil && tracker.info(ids[2]) != nil ? "ok   " : "FAIL ") the windows left behind are still known\n"
    let back = await Task.detached { () -> (Bool, Double) in
        let t = Date()
        return (Desktops.go(to: home), Date().timeIntervalSince(t))
    }.value
    o +=
        "\(back.0 && Desktops.isShowing(home) ? "ok   " : "FAIL ") and back to the first desktop, in \(String(format: "%.1f", back.1)) s\n"
    return o
}
private extension Array {
    func chunked(_ n: Int) -> [[Element]] {
        stride(from: 0, to: count, by: n).map { Array(self[$0..<Swift.min($0 + n, count)]) }
    }
}
