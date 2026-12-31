// One connected PC: pairing, then everything it asks for.
import AppKit

/// How the session reaches the menu-bar app. All methods are called on the main thread.
@MainActor protocol SessionOwner: AnyObject {
    var pairingAllowed: Bool { get }
    func askToPair(name: String, code: String, session: Session, answer: @escaping (Bool) -> Void)
    func pairingEnded(_ session: Session)
    func sessionReady(_ session: Session)
    func sessionEnded(_ session: Session, reason: String)
}

final class Session: @unchecked Sendable {
    let channel: Channel
    private(set) var peerName = "PC", peerKey = ""
    let from: [UInt8], started = Date()  // the PC's address, and when it connected
    var isTrusted: Bool { ready }
    private weak var owner: SessionOwner?
    private let tracker: WindowTracker, input: InputController, menus = MenuReader(), bar = MenuBar()
    // the app in front when a menu bar item was opened from the PC
    private var frontBefore: pid_t?
    private let lock = NSLock()
    private var streams: [CGWindowID: WindowStream] = [:]
    private var observers: [NSObjectProtocol] = [], timer: Timer?, activity: NSObjectProtocol?,
        screens: NSObjectProtocol?
    private var clipboardCount = NSPasteboard.general.changeCount, cursorData: Data?
    private var ready = false, askedForClipboard = false, beat = 0

    init(channel: Channel, owner: SessionOwner) {
        let t = WindowTracker()
        tracker = t
        input = InputController(tracker: t)
        self.channel = channel
        self.owner = owner
        from = addressBytes(channel.connection.endpoint)
    }

    func start() {
        channel.onClose = { [weak self] in DispatchQueue.main.async { self?.end("Disconnected") } }
        channel.start()
        Task {
            do {
                let slow = deadline(10)  // strangers get ten seconds
                try await channel.handshake(identity: Store.shared.identity)
                let hello = try await channel.receive()
                slow.cancel()
                guard hello.type == Msg.hello else { throw PortholeError("unexpected message") }
                try await greet(hello)
                channel.trusted()
                await MainActor.run { self.begin() }
                while true {
                    let m = try await channel.receive()
                    try handle(m)
                }
            } catch { channel.close() }
        }
    }

    /// Hangs up unless cancelled in time, so nobody can hold a connection open by saying nothing.
    private func deadline(_ seconds: Double) -> Task<Void, Error> {
        Task {
            try await Task.sleep(nanoseconds: UInt64(seconds * 1e9))
            self.channel.close()
        }
    }

    private func greet(_ hello: Message) async throws {
        let r = Reader(hello.body), version = try r.u32(), name = try r.str()
        _ = try r.str()
        let theyKnowUs = try r.u8() == 1, key = channel.remoteStatic, weKnowThem = Store.shared.trusts(key)
        // without line breaks or the invisible characters that reorder text and could disguise a name
        peerName =
            String(
                String.UnicodeScalarView(
                    name.unicodeScalars.filter {
                        ![.control, .format, .lineSeparator, .paragraphSeparator].contains(
                            $0.properties.generalCategory)
                    })
            ).prefix(60).description
        if peerName.isEmpty { peerName = "PC" }
        peerKey = Store.hex(key)
        let allowed = await MainActor.run { self.owner?.pairingAllowed ?? false }
        let macName = Host.current().localizedName ?? "Mac"
        channel.send(
            Msg.hello, Writer().u32(protocolVersion).str(macName).str("macos").flag(weKnowThem).flag(allowed).data)
        guard version == protocolVersion else { throw PortholeError("different version") }
        if weKnowThem && theyKnowUs {
            channel.send(Msg.ready)
            return
        }
        guard allowed else {
            channel.send(Msg.notice, Writer().u8(1).str("This Mac is not accepting new computers right now.").data)
            try await Task.sleep(nanoseconds: 300_000_000)
            throw PortholeError("not paired")
        }
        let hostNonce = randomData(32)
        channel.send(Msg.pairCommit, pairCommit(hostNonce: hostNonce, hash: channel.hash))
        let quick = deadline(10)
        let m = try await channel.receive()
        quick.cancel()
        guard m.type == Msg.pairNonce, m.body.count == 32 else { throw PortholeError("pairing failed") }
        channel.send(Msg.pairReveal, hostNonce)
        let code = pairCode(hash: channel.hash, hostNonce: hostNonce, viewerNonce: m.body)
        let patience = deadline(180)  // people need longer
        let yes = await withCheckedContinuation { (c: CheckedContinuation<Bool, Never>) in
            DispatchQueue.main.async {
                guard let owner = self.owner else {
                    c.resume(returning: false)
                    return
                }
                owner.askToPair(name: self.peerName, code: code, session: self) { c.resume(returning: $0) }
            }
        }
        channel.send(Msg.pairConfirm, Data([yes ? 1 : 0]))
        guard yes else {
            try await Task.sleep(nanoseconds: 300_000_000)
            throw PortholeError("pairing refused")
        }
        let theirs = try await channel.receive()
        patience.cancel()
        guard theirs.type == Msg.pairConfirm, theirs.body == Data([1]) else {
            throw PortholeError("the PC said the codes differ")
        }
        Store.shared.trust(key, name: peerName)
        channel.send(Msg.ready)
    }

    /// The PC is trusted from here on.
    @MainActor private func begin() {
        if channel.isClosed { return }
        ready = true
        activity = ProcessInfo.processInfo.beginActivity(
            options: [.userInitiated, .idleDisplaySleepDisabled], reason: "Showing apps on another computer")
        tracker.onOpen = { [weak self] w in
            self?.channel.send(
                Msg.winOpen,
                Writer().u32(w.wid).str(w.app).str(w.title).u8(w.kind).u8(w.flags).u32(w.parent).f32(w.frame.minX).f32(
                    w.frame.minY
                ).f32(w.frame.width).f32(w.frame.height).f32(w.margins.radius).data)
        }
        tracker.onUpdate = { [weak self] old, w in
            self?.channel.send(
                Msg.winUpdate,
                Writer().u32(w.wid).str(w.title).u8(w.flags).f32(w.frame.minX).f32(w.frame.minY).f32(w.frame.width).f32(
                    w.frame.height
                ).data)
            if old.frame.size != w.frame.size || old.margins != w.margins {
                self?.stream(w.wid)?.resized(w.frame.size, w.margins)
            }
            if old.frame != w.frame { DispatchQueue.main.async { self?.checkDensity(w.wid) } }
        }
        tracker.onGone = { [weak self] wid in
            self?.removeStream(wid)
            self?.channel.send(Msg.winGone, Writer().u32(wid).data)
        }
        tracker.onDesktops = { [weak self] all in
            let w = Writer().u32(UInt32(all.count))
            for d in all { w.u64(d.id).str(d.key).u8((d.showing ? 1 : 0) | (d.fullScreen ? 2 : 0)) }
            self?.channel.send(Msg.desktops, w.data)
        }
        tracker.onList = { [weak self] all in
            let w = Writer().u32(UInt32(min(all.count, 1000)))
            for i in all.prefix(1000) {
                w.u32(i.wid).str(i.app).str(String(i.title.prefix(300))).flag(i.minimised).u8(
                    UInt8(min(i.on.count, 255)))
                for d in i.on.prefix(255) { w.u64(d) }
            }
            self?.channel.send(Msg.windows, w.data)
        }
        bar.onItems = { [weak self] list, height in
            let w = Writer().f32(height).u32(UInt32(min(list.count, 100)))
            for i in list.prefix(100) {
                w.str(String(i.key.prefix(150))).str(String(i.name.prefix(100))).str(String(i.detail.prefix(200))).str(
                    i.app
                ).flag(i.press).f32(i.width)
            }
            self?.channel.send(Msg.bar, w.data)
        }
        bar.onPicture = { [weak self] key, png in
            self?.channel.send(Msg.barPicture, Writer().str(String(key.prefix(150))).blob(png).data)
        }
        bar.onPower = { [weak self] p in
            self?.channel.send(
                Msg.power,
                Writer().u8(p?.percent ?? 255).u8(
                    (p?.charging == true ? 1 : 0) | (p?.plugged == true ? 2 : 0) | (p?.saving == true ? 4 : 0)
                ).u16(p?.minutes ?? 0xFFFF).data)
        }
        bar.onFront = { [weak self] id, name in self?.channel.send(Msg.frontApp, Writer().str(id).str(name).data) }
        tracker.onPanelGone = { [weak self] in self?.lookForOpened(10) }
        tracker.start()
        channel.whenDrained { [weak self] in self?.allStreams().forEach { $0.roomAvailable() } }
        let center = NSWorkspace.shared.notificationCenter
        for (name, running) in [
            (NSWorkspace.didLaunchApplicationNotification, true),
            (NSWorkspace.didTerminateApplicationNotification, false),
        ] {
            observers.append(
                center.addObserver(forName: name, object: nil, queue: .main) { [weak self] n in
                    guard let a = n.userInfo?[NSWorkspace.applicationUserInfoKey] as? NSRunningApplication,
                        a.activationPolicy == .regular, let id = a.bundleIdentifier
                    else { return }
                    self?.channel.send(Msg.app, Writer().str(id).str(a.localizedName ?? id).flag(running).data)
                })
        }
        observers.append(
            center.addObserver(forName: NSWorkspace.activeSpaceDidChangeNotification, object: nil, queue: .main) {
                [weak self] _ in self?.tracker.desktopSwitched()
            })
        screens = NotificationCenter.default.addObserver(
            forName: NSApplication.didChangeScreenParametersNotification, object: nil, queue: .main
        ) { [weak self] _ in
            DispatchQueue.main.async {
                guard let self = self else { return }
                for s in self.allStreams() { self.checkDensity(s.wid) }
            }
        }
        timer = Timer.scheduledTimer(withTimeInterval: 0.1, repeats: true) { [weak self] _ in
            DispatchQueue.main.async { self?.watchCursorAndClipboard() }
        }
        timer?.tolerance = 0.03
        if !CGPreflightScreenCaptureAccess() {
            notice(
                2,
                "The Mac hasn’t allowed Porthole to record the screen yet. On the Mac, open Porthole’s menu to fix this."
            )
        } else if !AXIsProcessTrusted() {
            notice(
                2,
                "You can see Mac apps but not click, type or resize yet. On the Mac, open System Settings › Privacy & Security › Accessibility and turn on Porthole."
            )
        }
        owner?.sessionReady(self)
    }
    /// Safe to call twice.
    @MainActor func end(_ reason: String) {
        channel.close()
        timer?.invalidate()
        timer = nil
        observers.forEach { NSWorkspace.shared.notificationCenter.removeObserver($0) }
        observers = []
        if let s = screens {
            NotificationCenter.default.removeObserver(s)
            screens = nil
        }
        bar.close(tracker)
        bar.stop()
        tracker.stop()
        allStreams().forEach { $0.stop() }
        lock.lock()
        streams = [:]
        lock.unlock()
        if ready {
            let input = self.input
            input.queue.async { input.releaseAll() }
        }
        ready = false
        if let a = activity {
            ProcessInfo.processInfo.endActivity(a)
            activity = nil
        }
        owner?.pairingEnded(self)
        owner?.sessionEnded(self, reason: reason)
        owner = nil
    }

    /// Tells a window's stream how many pixels per point its current screen has.
    @MainActor private func checkDensity(_ wid: CGWindowID) {
        guard let s = stream(wid), let w = tracker.info(wid) else { return }
        let top = NSScreen.screens.first?.frame.maxY ?? 0
        func shared(_ x: NSScreen) -> CGFloat {
            let i = CGRect(x: x.frame.minX, y: top - x.frame.maxY, width: x.frame.width, height: x.frame.height)
                .intersection(w.frame)
            return i.isNull ? 0 : i.width * i.height
        }
        if let best = NSScreen.screens.max(by: { shared($0) < shared($1) }), shared(best) > 0 {
            s.density(best.backingScaleFactor)
        }
    }
    private func stream(_ wid: CGWindowID) -> WindowStream? {
        lock.lock()
        defer { lock.unlock() }
        return streams[wid]
    }
    private func allStreams() -> [WindowStream] {
        lock.lock()
        defer { lock.unlock() }
        return Array(streams.values)
    }
    private func removeStream(_ wid: CGWindowID) {
        lock.lock()
        let s = streams.removeValue(forKey: wid)
        lock.unlock()
        s?.stop()
    }
    private func notice(_ code: UInt8, _ text: String) { channel.send(Msg.notice, Writer().u8(code).str(text).data) }

    // Runs on the receiving task. Throws (and so disconnects) on malformed messages.
    private func handle(_ m: Message) throws {
        let r = Reader(m.body)
        switch m.type {
        case Msg.ping: channel.send(Msg.pong, m.body)
        case Msg.listApps: sendApps()
        case Msg.openApp:
            // 1: only watch its windows, don't open or activate it. 2: windows on every desktop
            let app = try r.str(), how = r.atEnd ? 0 : try r.u8()
            openApp(app, watchOnly: how & 1 != 0, everyDesktop: how & 2 != 0)
        case Msg.quitApp:
            let app = try r.str(), force = try r.u8() == 1
            quitApp(app, force: force)
        case Msg.goDesktop:
            let id = try r.u64()
            input.queue.async {
                if !Desktops.go(to: id) { self.notice(4, "The Mac couldn’t switch to that desktop.") }
                self.tracker.desktopSwitched()
            }
        case Msg.barWatch: bar.watch(try r.u8())
        case Msg.barPress:
            let key = try r.str(), right = try r.u8() == 1
            lock.lock()
            frontBefore = NSWorkspace.shared.frontmostApplication?.processIdentifier
            lock.unlock()
            bar.press(key, right: right, tracker)
        case Msg.barClose: bar.close(tracker)
        case Msg.stopApp:
            let app = try r.str()
            tracker.untrack(app) { [weak self] ids in for i in ids { self?.removeStream(i) } }
        case Msg.winStream:
            let wid = try r.u32(), asked = try r.f32(), fps = Int(try r.u8()), scale = min(max(asked, 0.5), 4)
            guard let w = tracker.info(wid) else { return }
            if let s = stream(wid) {
                s.configure(scale: scale, fps: fps)
                return
            }
            let s = WindowStream(
                wid: wid, points: w.frame.size, margins: w.margins, handle: tracker.handle(wid), scale: scale, fps: fps,
                channel: channel)
            lock.lock()
            streams[wid] = s
            lock.unlock()
        case Msg.winPause:
            let wid = try r.u32(), p = try r.u8() == 1
            stream(wid)?.pause(p)
        case Msg.winKeyframe:
            let wid = try r.u32()
            stream(wid)?.keyframe()
        case Msg.winResize:
            let wid = try r.u32(), w = try r.f32(), h = try r.f32()
            input.queue.async { self.tracker.resize(wid, to: CGSize(width: w, height: h)) }
        case Msg.winClose:
            let wid = try r.u32()
            input.queue.async { self.tracker.close(wid) }
        case Msg.winFocus:
            let wid = try r.u32()
            forgetFront()
            input.focus(wid)
        case Msg.mouse:
            let wid = try r.u32(), kind = try r.u8(), button = try r.u8(), clicks = try r.u8(), held = try r.u8(),
                x = try r.f32(), y = try r.f32(), mods = Mods(rawValue: try r.u16())
            input.queue.async {
                self.input.mouse(
                    wid: wid, kind: kind, button: button, clicks: clicks, held: held, x: x, y: y, mods: mods)
            }
        case Msg.scroll:
            let wid = try r.u32(), x = try r.f32(), y = try r.f32(), dx = try r.f32(), dy = try r.f32(),
                mods = Mods(rawValue: try r.u16())
            input.queue.async { self.input.scroll(wid: wid, x: x, y: y, dx: dx, dy: dy, mods: mods) }
        case Msg.key:
            let wid = try r.u32(), hid = try r.u16(), down = try r.u8() == 1, mods = Mods(rawValue: try r.u16())
            input.queue.async { self.input.key(wid: wid, hid: hid, down: down, mods: mods) }
        case Msg.text:
            let wid = try r.u32(), s = try r.str()
            input.queue.async { self.input.text(wid: wid, s) }
        case Msg.clip:
            // on the input queue, so a paste that follows sees the new clipboard
            input.queue.async {
                DispatchQueue.main.sync {
                    try? Clip.write(m.body, .general)
                    self.clipboardCount = NSPasteboard.general.changeCount
                }
            }
        case Msg.menuGet:
            let app = try r.str()
            menus.read(app: app) { [weak self] serial, items in
                let w = Writer().str(app).u32(serial).u32(UInt32(items.count))
                for i in items { w.u8(i.depth).u8(i.flags).str(i.title).str(i.shortcut) }
                self?.channel.send(Msg.menu, w.data)
            }
        case Msg.menuPick:
            let app = try r.str(), serial = try r.u32(), index = Int(try r.u32())
            menus.pick(app: app, serial: serial, index: index)
        // from a newer version: ignore
        default: break
        }
    }

    private func forgetFront() {
        lock.lock()
        frontBefore = nil
        lock.unlock()
    }
    /// Choosing something like "Battery Settings…" opens an app on the Mac. Tell the PC which, so it can show it too.
    private func lookForOpened(_ tries: Int) {
        lock.lock()
        let before = frontBefore
        lock.unlock()
        guard let old = before, tries > 0 else {
            forgetFront()
            return
        }
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.2) { [weak self] in
            guard let self = self else { return }
            guard let a = NSWorkspace.shared.frontmostApplication, a.processIdentifier != old,
                let id = a.bundleIdentifier, id != Bundle.main.bundleIdentifier,
                self.tracker.hasWindow(a.processIdentifier)
            else {
                self.lookForOpened(tries - 1)
                return
            }
            self.lock.lock()
            let still = self.frontBefore != nil
            self.lock.unlock()
            self.forgetFront()
            if still { self.channel.send(Msg.barOpened, Writer().str(id).data) }
        }
    }

    private func sendApps() {
        DispatchQueue.global(qos: .userInitiated).async {
            let apps = AppCatalog.list()
            for a in apps { self.channel.send(Msg.app, Writer().str(a.id).str(a.name).flag(a.running).data) }
            for a in apps.sorted(by: { $0.running && !$1.running }) {
                if self.channel.isClosed { return }
                autoreleasepool {
                    if let png = AppCatalog.iconPNG(a.url) {
                        self.channel.send(Msg.appIcon, Writer().str(a.id).blob(png).data)
                    }
                }
            }
            self.channel.send(Msg.appsDone)
        }
    }
    private func quitApp(_ id: String, force: Bool) {
        DispatchQueue.main.async { [weak self] in
            guard id != Bundle.main.bundleIdentifier,
                let a = NSRunningApplication.runningApplications(withBundleIdentifier: id).first
            else { return }
            if force { a.forceTerminate() } else { a.terminate() }
            DispatchQueue.main.asyncAfter(deadline: .now() + 4) {
                if !a.isTerminated {
                    self?.notice(
                        4,
                        "\(a.localizedName ?? "The app") is still open. It may be asking whether to save something: open it to see."
                    )
                }
            }
        }
    }
    private func openApp(_ id: String, watchOnly: Bool, everyDesktop: Bool) {
        DispatchQueue.main.async { [weak self] in
            guard let self = self else { return }
            guard id != Bundle.main.bundleIdentifier,
                let url = NSWorkspace.shared.urlForApplication(withBundleIdentifier: id)
            else {
                self.notice(3, "That app isn’t on the Mac any more.")
                return
            }
            self.tracker.track(id, everyDesktop: everyDesktop)
            if watchOnly { return }
            let c = NSWorkspace.OpenConfiguration()
            // for a running app this also brings back its window if it was closed
            c.activates = true
            NSWorkspace.shared.openApplication(at: url, configuration: c) { [weak self] _, error in
                if let e = error { self?.notice(3, "The Mac couldn’t open that app: \(e.localizedDescription)") }
            }
        }
    }

    @MainActor private func watchCursorAndClipboard() {
        beat += 1
        // less often while nobody at the PC is using this Mac
        if !input.recentlyUsed && beat % 4 != 0 { return }
        let p = NSPasteboard.general
        if p.changeCount != clipboardCount {
            clipboardCount = p.changeCount
            if Clip.mayRead { if let d = Clip.read(p) { channel.send(Msg.clip, d) } } else { askForClipboard() }
        }
        // the pointer only matters while the PC is using this Mac
        guard input.recentlyUsed else { return }
        if let c = NSCursor.currentSystem, let tiff = c.image.tiffRepresentation, tiff != cursorData {
            cursorData = tiff
            if let png = NSBitmapImageRep(data: tiff)?.representation(using: .png, properties: [:]) {
                channel.send(
                    Msg.cursor,
                    Writer().f32(c.hotSpot.x).f32(c.hotSpot.y).f32(c.image.size.width).f32(c.image.size.height).blob(
                        png
                    ).data)
            }
        }
    }
    /// macOS lists an app in its clipboard settings only after the app has tried to read once, so try, away from
    /// the main thread: the question it asks blocks.
    @MainActor private func askForClipboard() {
        if askedForClipboard { return }
        askedForClipboard = true
        notice(
            4,
            "To paste on the PC what you copy on the Mac: on the Mac, open Porthole’s menu, choose “Allow Copying to the PC…” and set Porthole to Allow."
        )
        if Clip.neverAsked {
            DispatchQueue.global(qos: .utility).async { _ = NSPasteboard.general.string(forType: .string) }
        }
    }
}
