// The menu-bar app on the Mac.
import AppKit
import Network
import ServiceManagement

@MainActor final class AppDelegate: NSObject, NSApplicationDelegate, NSMenuDelegate, SessionOwner {
    private var statusItem: NSStatusItem!
    private var listener: NWListener?
    private var sessions: [ObjectIdentifier: Session] = [:], active: Session?
    private var pairingUntil: Date?, pairingWindow: PairingWindow?
    private var status = "Starting…", port = portholePort

    func applicationDidFinishLaunching(_ note: Notification) {
        statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
        statusItem.button?.image = NSImage(
            systemSymbolName: "macwindow.on.rectangle", accessibilityDescription: "Porthole")
        let menu = NSMenu()
        menu.delegate = self
        statusItem.menu = menu
        listen()
        if !CGPreflightScreenCaptureAccess() { CGRequestScreenCaptureAccess() }
        if !AXIsProcessTrusted() { askForAccessibility() }
        if Store.shared.trusted.isEmpty { startPairing() }
    }
    private func askForAccessibility() {
        _ = AXIsProcessTrustedWithOptions(["AXTrustedCheckOptionPrompt": true] as CFDictionary)
    }

    private func listen() {
        let tcp = NWProtocolTCP.Options()
        tcp.noDelay = true
        tcp.enableKeepalive = true
        tcp.keepaliveIdle = 5
        tcp.keepaliveInterval = 3
        tcp.keepaliveCount = 3
        let params = NWParameters(tls: nil, tcp: tcp)
        params.allowLocalEndpointReuse = true
        do {
            let l = try NWListener(using: params, on: NWEndpoint.Port(rawValue: port)!)
            // only ever announced on the local network
            l.service = NWListener.Service(
                name: Host.current().localizedName ?? "Mac", type: "_porthole._tcp", domain: "local.")
            l.stateUpdateHandler = { [weak self] s in DispatchQueue.main.async { self?.listenerChanged(s) } }
            l.newConnectionHandler = { [weak self] c in DispatchQueue.main.async { self?.accept(c) } }
            l.start(queue: .main)
            listener = l
        } catch { status = "Can’t listen: \(error.localizedDescription)" }
    }
    private func listenerChanged(_ s: NWListener.State) {
        switch s {
        case .ready: status = "Ready"
        case .failed(let e):
            status = "Can’t listen: \(e.localizedDescription)"
            listener = nil
            DispatchQueue.main.asyncAfter(deadline: .now() + 5) { [weak self] in self?.listen() }
        default: break
        }
    }
    private func accept(_ c: NWConnection) {
        let from = addressBytes(c.endpoint)
        guard isNear(c.endpoint), !isThisMac(from) else {
            c.cancel()
            return
        }
        // Computers that haven't proved who they are share a few places. A new one takes over the oldest, first
        // from the same
        // address, so nobody can keep your PC out by holding connections open.
        let
            waiting = sessions.filter { !$0.value.isTrusted && pairingWindow?.isAsking(for: $0.key) != true }.values
                .sorted { $0.started < $1.started }, same = waiting.filter { $0.from == from }
        if same.count >= 3 { same[0].end("Replaced") } else if waiting.count >= 12 { waiting[0].end("Replaced") }
        let s = Session(channel: Channel(c), owner: self)
        sessions[ObjectIdentifier(s)] = s
        s.start()
    }

    // MARK: SessionOwner
    var pairingAllowed: Bool { pairingUntil.map { $0 > Date() } ?? false }
    func askToPair(name: String, code: String, session: Session, answer: @escaping (Bool) -> Void) {
        guard pairingAllowed, let w = pairingWindow, !w.isAsking else {
            answer(false)
            return
        }
        w.ask(name: name, code: code, for: ObjectIdentifier(session)) { [weak self] yes in
            if yes { self?.pairingUntil = nil }
            answer(yes)
        }
    }
    func pairingEnded(_ s: Session) { pairingWindow?.cancel(ObjectIdentifier(s)) }
    func sessionReady(_ s: Session) {
        if let old = active, old !== s { old.end("Replaced by a newer connection") }
        active = s
        pairingUntil = nil
        pairingWindow?.finished(s.peerName)
        statusItem.button?.image = NSImage(
            systemSymbolName: "macwindow.badge.plus", accessibilityDescription: "Porthole, in use")
    }
    func sessionEnded(_ s: Session, reason: String) {
        sessions[ObjectIdentifier(s)] = nil
        if active === s {
            active = nil
            statusItem.button?.image = NSImage(
                systemSymbolName: "macwindow.on.rectangle", accessibilityDescription: "Porthole")
        }
    }

    // MARK: menu
    func menuNeedsUpdate(_ menu: NSMenu) {
        menu.removeAllItems()
        func add(_ title: String, _ action: Selector? = nil, on: Bool = false, info: Any? = nil) {
            let i = NSMenuItem(title: title, action: action, keyEquivalent: "")
            i.target = self
            i.isEnabled = action != nil
            i.state = on ? .on : .off
            i.representedObject = info
            menu.addItem(i)
        }
        menu.autoenablesItems = false
        add(active.map { "Showing apps on \($0.peerName)" } ?? status)
        for a in localAddresses() { add("This Mac’s address: \(a)") }
        menu.addItem(.separator())
        if !CGPreflightScreenCaptureAccess() { add("⚠️ Allow Screen Recording…", #selector(openScreenSettings)) }
        if !AXIsProcessTrusted() { add("⚠️ Allow Accessibility…", #selector(openAccessibilitySettings)) }
        if !Clip.mayRead { add("⚠️ Allow Copying to the PC…", #selector(openClipboardSettings)) }
        if active != nil { add("Disconnect", #selector(disconnect)) }
        add("Pair a New Computer…", #selector(startPairing))
        let known = Store.shared.trusted
        if !known.isEmpty {
            let sub = NSMenu(), top = NSMenuItem(title: "Paired Computers", action: nil, keyEquivalent: "")
            for t in known {
                let i = NSMenuItem(title: "Forget “\(t.name)”", action: #selector(forget(_:)), keyEquivalent: "")
                i.target = self
                i.representedObject = t.key
                sub.addItem(i)
            }
            top.submenu = sub
            menu.addItem(top)
        }
        menu.addItem(.separator())
        add("Open at Login", #selector(toggleLogin), on: SMAppService.mainApp.status == .enabled)
        add("Quit Porthole", #selector(quit))
    }
    @objc private func disconnect() { active?.end("Disconnected here") }
    @objc private func quit() {
        active?.end("Quit")
        NSApp.terminate(nil)
    }
    @objc private func forget(_ i: NSMenuItem) {
        guard let k = i.representedObject as? String else { return }
        Store.shared.forget(k)
        for s in sessions.values where s.peerKey == k { s.end("Forgotten") }
    }
    @objc private func toggleLogin() {
        do {
            if SMAppService.mainApp.status == .enabled {
                try SMAppService.mainApp.unregister()
            } else {
                try SMAppService.mainApp.register()
            }
        } catch { NSAlert(error: error).runModal() }
    }
    @objc private func openScreenSettings() {
        CGRequestScreenCaptureAccess()
        settings("Privacy_ScreenCapture")
    }
    @objc private func openAccessibilitySettings() {
        askForAccessibility()
        settings("Privacy_Accessibility")
    }
    @objc private func openClipboardSettings() {
        // the first attempt to read makes macOS ask, and only then does Porthole appear on the settings page
        if Clip.neverAsked {
            DispatchQueue.global().async {
                _ = NSPasteboard.general.string(forType: .string)
                DispatchQueue.main.async { self.settings("Privacy_Pasteboard") }
            }
        } else {
            settings("Privacy_Pasteboard")
        }
    }
    private func settings(_ pane: String) {
        if let u = URL(string: "x-apple.systempreferences:com.apple.preference.security?\(pane)") {
            NSWorkspace.shared.open(u)
        }
    }
    @objc private func startPairing() {
        pairingUntil = Date().addingTimeInterval(300)
        if pairingWindow == nil { pairingWindow = PairingWindow() }
        pairingWindow?.onClose = { [weak self] in self?.pairingUntil = nil }
        pairingWindow?.waiting(localAddresses())
    }
}

/// Shows "waiting", then the six digits to compare.
@MainActor final class PairingWindow: NSObject, NSWindowDelegate {
    private let window = NSWindow(
        contentRect: NSRect(x: 0, y: 0, width: 440, height: 250), styleMask: [.titled, .closable], backing: .buffered,
        defer: false)
    private let heading = NSTextField(labelWithString: ""), code = NSTextField(labelWithString: ""),
        detail = NSTextField(wrappingLabelWithString: "")
    private let yes = NSButton(title: "Yes, They Match", target: nil, action: nil),
        no = NSButton(title: "They’re Different", target: nil, action: nil)
    private var answer: ((Bool) -> Void)?, asker: ObjectIdentifier?
    var onClose: (() -> Void)?
    var isAsking: Bool { answer != nil }
    func isAsking(for id: ObjectIdentifier) -> Bool { isAsking && asker == id }

    override init() {
        super.init()
        window.title = "Pair a New Computer"
        window.isReleasedWhenClosed = false
        window.delegate = self
        heading.font = .systemFont(ofSize: 17, weight: .semibold)
        code.font = .monospacedDigitSystemFont(ofSize: 48, weight: .semibold)
        code.textColor = .controlAccentColor
        detail.textColor = .secondaryLabelColor
        detail.preferredMaxLayoutWidth = 392
        yes.target = self
        yes.action = #selector(sayYes)
        no.target = self
        no.action = #selector(sayNo)
        let buttons = NSStackView(views: [no, yes])
        buttons.spacing = 10
        let stack = NSStackView(views: [heading, code, detail, buttons])
        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = 14
        stack.edgeInsets = NSEdgeInsets(top: 22, left: 24, bottom: 22, right: 24)
        window.contentView = stack
    }
    private func show() {
        window.setContentSize(window.contentView!.fittingSize)
        window.center()
        NSApp.activate(ignoringOtherApps: true)
        window.makeKeyAndOrderFront(nil)
    }
    func waiting(_ addresses: [String]) {
        if isAsking {
            show()
            return
        }
        heading.stringValue = "Now open Porthole on your PC"
        code.isHidden = true
        yes.isHidden = true
        no.isHidden = true
        detail.stringValue =
            "Choose this Mac from the list there"
            + (addresses.isEmpty ? "." : ", or type its address: \(addresses.joined(separator: " or ")).")
            + " New computers can pair for the next five minutes, while this window is open."
        show()
    }
    func ask(name: String, code digits: String, for id: ObjectIdentifier, answer: @escaping (Bool) -> Void) {
        self.answer = answer
        asker = id
        heading.stringValue = "Do both screens show this code?"
        code.stringValue = "\(digits.prefix(3)) \(digits.suffix(3))"
        code.isHidden = false
        yes.isHidden = false
        no.isHidden = false
        detail.stringValue =
            "“\(name)” wants to see and control apps on this Mac. Only continue if it’s your PC and it shows the same six digits."
        show()
    }
    private func reply(_ v: Bool) {
        let a = answer
        answer = nil
        asker = nil
        a?(v)
    }
    @objc private func sayYes() {
        heading.stringValue = "Now confirm on the PC"
        yes.isHidden = true
        no.isHidden = true
        reply(true)
    }
    @objc private func sayNo() {
        reply(false)
        window.close()
    }
    func cancel(_ id: ObjectIdentifier) {
        if asker == id {
            reply(false)
            window.close()
        }
    }
    func finished(_ name: String) { if window.isVisible && !isAsking { window.close() } }
    func windowWillClose(_ n: Notification) {
        reply(false)
        onClose?()
    }
}

func localAddresses() -> [String] {
    var out: [String] = [], list: UnsafeMutablePointer<ifaddrs>?
    guard getifaddrs(&list) == 0 else { return [] }
    defer { freeifaddrs(list) }
    var p = list
    while let i = p {
        p = i.pointee.ifa_next
        guard let a = i.pointee.ifa_addr, a.pointee.sa_family == UInt8(AF_INET) else { continue }
        var name = [CChar](repeating: 0, count: Int(NI_MAXHOST))
        guard getnameinfo(a, socklen_t(a.pointee.sa_len), &name, socklen_t(name.count), nil, 0, NI_NUMERICHOST) == 0
        else { continue }
        let s = String(cString: name), b = s.split(separator: ".").compactMap { UInt8($0) }
        if isLocalV4(b) && b[0] != 127 && b[0] != 169 { out.append(s) }
    }
    return out
}

if CommandLine.arguments.count == 3 && CommandLine.arguments[1] == "--selftest" {
    exit(runSelfTest(CommandLine.arguments[2]) ? 0 : 1)
}
let application = NSApplication.shared
if CommandLine.arguments.contains("--capturetest") {
    application.setActivationPolicy(.accessory)
    Task { @MainActor in
        if CommandLine.arguments.contains("boxes") {
            await runTypingBoxes(
                far: CommandLine.arguments.contains("far"), codes: CommandLine.arguments.contains("codes"))
        }
        let
            text =
                CommandLine.arguments.contains("menu")
                ? await runMenuTest()
                : CommandLine.arguments.contains("rates")
                    ? await runRateTest()
                    : CommandLine.arguments.contains("bar") || CommandLine.arguments.contains("barpress")
                        ? await runBarTest(press: CommandLine.arguments.contains("barpress"))
                        : ["input", "travel", "letters"].contains(where: { CommandLine.arguments.contains($0) })
                            ? await runInputTest(
                                travel: CommandLine.arguments.contains("travel"),
                                letters: CommandLine.arguments.contains("letters"))
                            : CommandLine.arguments.contains("desktops")
                                ? await runDesktopTest() : await runCaptureTest(),
            file = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent(
                "Library/Application Support/Porthole/capture-test.txt")
        try? text.write(to: file, atomically: true, encoding: .utf8)
        exit(text.contains("FAIL") ? 1 : 0)
    }
    application.run()
}
let delegate = MainActor.assumeIsolated { AppDelegate() }  // top-level code runs on the main thread
application.delegate = delegate
application.setActivationPolicy(.accessory)
application.run()
