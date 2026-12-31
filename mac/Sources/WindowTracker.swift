// Watches the windows of the apps being shown on the PC: new ones, moved ones, closed ones, menus and dialogs.
import AppKit
import QuartzCore
@preconcurrency import ScreenCaptureKit

struct WindowInfo: Equatable {
    var wid: CGWindowID, pid: pid_t, app: String, title: String
    var kind: UInt8  // 0 normal, 1 dialog, 2 pop-up
    var flags: UInt8  // 1 resizable, 2 closable
    var parent: CGWindowID, frame: CGRect  // frame is the visible part
    var margins = Margins.zero  // what is invisible around it (pop-ups only)
}
/// One line in the PC's list of everything that's open, on every desktop.
struct WindowItem: Equatable { var wid: CGWindowID, app: String, title: String, minimised: Bool, on: [UInt64] }
struct Seen { let wid: CGWindowID, pid: pid_t, layer: Int, frame: CGRect, name: String }

private func onScreenWindows() -> [Seen] {  // front to back
    read(CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID))
}
private func describe(_ ids: [CGWindowID]) -> [Seen] {
    if ids.isEmpty { return [] }
    var raw = ids.map { UnsafeRawPointer(bitPattern: UInt($0)) }
    return read(CGWindowListCreateDescriptionFromArray(CFArrayCreate(nil, &raw, raw.count, nil)))
}
private func read(_ list: CFArray?) -> [Seen] {
    (list as? [[String: Any]] ?? []).compactMap { d in
        guard let wid = (d[kCGWindowNumber as String] as? NSNumber)?.uint32Value,
            let pid = (d[kCGWindowOwnerPID as String] as? NSNumber)?.int32Value,
            let layer = (d[kCGWindowLayer as String] as? NSNumber)?.intValue,
            let b = d[kCGWindowBounds as String] as? NSDictionary,
            let frame = CGRect(dictionaryRepresentation: b as CFDictionary)
        else { return nil }
        let alpha = (d[kCGWindowAlpha as String] as? NSNumber)?.doubleValue ?? 1
        if alpha < 0.05 || frame.width < 8 || frame.height < 8 { return nil }
        return Seen(wid: wid, pid: pid, layer: layer, frame: frame, name: d[kCGWindowName as String] as? String ?? "")
    }
}

final class WindowTracker: @unchecked Sendable {
    let queue = DispatchQueue(label: "porthole.windows", qos: .userInitiated)
    var onOpen: ((WindowInfo) -> Void)?, onUpdate: ((WindowInfo, WindowInfo) -> Void)?, onGone: ((CGWindowID) -> Void)?
    var onDesktops: (([Desktop]) -> Void)?, onList: (([WindowItem]) -> Void)?
    private var timer: DispatchSourceTimer?
    private var apps = Set<String>(), waiting: [CGWindowID: Int] = [:]
    private var alertUntil = 0.0, refreshedAt = 0.0, listed = Set<CGWindowID>()
    private var margins: [CGWindowID: Margins] = [:], measuring = Set<CGWindowID>()
    // the PC knows about desktops and wants the windows on all of them
    private var everyDesktop = false
    private var desktops: [Desktop]?, items: [WindowItem]?, placed: [CGWindowID: [UInt64]] = [:],
        everything: [Seen] = [], away = Set<CGWindowID>()
    private var switchedAt = 0.0, overdue = true, names: [pid_t: String] = [:],
        searched: [CGWindowID: (tries: Int, at: Double)] = [:], minimised: [CGWindowID: (yes: Bool, tries: Int)] = [:]
    /// Waiting for, or showing, what a menu bar item opened. `before`: windows that were there already.
    private struct Panel {
        let pids: Set<pid_t>, before: Set<CGWindowID>, until: Double
        var root: CGWindowID = 0
    }
    private var panel: Panel?, measuredAt: [CGWindowID: Double] = [:]
    var onPanelGone: (() -> Void)?
    private let lock = NSLock()
    private var found: [CGWindowID: SCWindow] = [:]
    private var known: [CGWindowID: WindowInfo] = [:], elements: [CGWindowID: AXUIElement] = [:],
        lastFocus: [pid_t: CGWindowID] = [:]

    func start() {
        let t = DispatchSource.makeTimerSource(queue: queue)
        t.schedule(deadline: .now())
        t.setEventHandler { [weak self] in
            self?.scan()
            self?.next()
        }
        t.resume()
        timer = t
    }
    /// Ten looks a second while something is going on, fewer when it's quiet: each one asks macOS about every window.
    private func next() {
        lock.lock()
        let busy = CACurrentMediaTime() < alertUntil
        lock.unlock()
        timer?.schedule(deadline: .now() + .milliseconds(busy ? 100 : 350), leeway: .milliseconds(busy ? 10 : 50))
    }
    /// Something happened, such as input from the PC: look often for the next few seconds.
    func stayAlert() {
        lock.lock()
        let now = CACurrentMediaTime(), was = now < alertUntil
        alertUntil = now + 3
        lock.unlock()
        if !was { queue.async { self.next() } }
    }
    func stop() {
        queue.async {
            self.timer?.cancel()
            self.timer = nil
            self.onOpen = nil
            self.onUpdate = nil
            self.onGone = nil
            self.onDesktops = nil
            self.onList = nil
            self.onPanelGone = nil
        }
    }

    func info(_ wid: CGWindowID) -> WindowInfo? {
        lock.lock()
        defer { lock.unlock() }
        return known[wid]
    }
    func all() -> [WindowInfo] {
        lock.lock()
        defer { lock.unlock() }
        return Array(known.values)
    }
    func element(_ wid: CGWindowID) -> AXUIElement? {
        lock.lock()
        defer { lock.unlock() }
        return elements[wid]
    }
    func scanSoon() { queue.async { self.scan() } }
    /// A click often opens a menu: look for it right away instead of at the next tick.
    func clicked() { for ms in [30, 70] { queue.asyncAfter(deadline: .now() + .milliseconds(ms)) { self.scan() } } }
    /// The capture handle from measuring a pop-up, which saves its stream from looking the window up again.
    func handle(_ wid: CGWindowID) -> SCWindow? {
        lock.lock()
        defer { lock.unlock() }
        return found[wid]
    }

    private func measure(_ wid: CGWindowID, tries: Int, settled: Bool = false) {
        if !measuring.insert(wid).inserted { return }
        Task {
            let r = await Popup.measure(wid)
            self.queue.async {
                self.measuring.remove(wid)
                if r == nil && tries > 0 && self.margins[wid] == nil {
                    self.queue.asyncAfter(deadline: .now() + 0.04) { self.measure(wid, tries: tries - 1) }
                    return
                }
                self.margins[wid] = r?.0 ?? self.margins[wid] ?? .zero
                if let w = r?.1 {
                    self.lock.lock()
                    self.found[wid] = w
                    self.lock.unlock()
                }
                self.scan()
                // again once any opening animation is over
                if !settled {
                    self.queue.asyncAfter(deadline: .now() + 0.3) {
                        if self.margins[wid] != nil { self.measure(wid, tries: 0, settled: true) }
                    }
                }
            }
        }
    }

    /// A menu bar item is about to be pressed: the next pop-up from one of these processes is what it opened.
    func expectPanel(from pids: Set<pid_t>) {
        stayAlert()
        queue.sync {
            self.panel = Panel(
                pids: pids, before: Set(onScreenWindows().map { $0.wid }), until: CACurrentMediaTime() + 5)
        }
        for ms in [80, 160, 240, 320] { queue.asyncAfter(deadline: .now() + .milliseconds(ms)) { self.scan() } }
    }
    var panelIsOpen: Bool {
        let ids = Set(all().filter { $0.app == MenuBar.app }.map { $0.wid })
        return !ids.isEmpty && onScreenWindows().contains { ids.contains($0.wid) }
    }
    var panelIsComing: Bool {
        queue.sync { panel.map { $0.root == 0 && CACurrentMediaTime() < $0.until - 4 } ?? false }
    }
    private func isPanel(_ s: Seen, _ before: [CGWindowID: WindowInfo]) -> Bool {
        if let w = before[s.wid] { return w.app == MenuBar.app }
        guard let p = panel else { return false }
        return p.pids.contains(s.pid) && s.layer > 0 && s.layer < 1000 && s.frame.width >= 40
            && !p.before.contains(s.wid)
    }

    /// Starts watching an app. Windows already being watched are announced again (the PC may have just reconnected).
    func track(_ app: String, everyDesktop every: Bool) {
        stayAlert()
        queue.async {
            self.everyDesktop = every
            self.overdue = true
            self.apps.insert(app)
            self.lock.lock()
            let again = self.known.values.filter { $0.app == app }
            self.lock.unlock()
            for w in again.sorted(by: { $0.kind < $1.kind }) { self.onOpen?(w) }
            self.scan()
        }
    }
    func untrack(_ app: String, removed: @escaping ([CGWindowID]) -> Void) {
        queue.async {
            self.apps.remove(app)
            self.lock.lock()
            let ids = self.known.values.filter { $0.app == app }.map { $0.wid }
            for i in ids {
                self.known[i] = nil
                self.elements[i] = nil
            }
            self.lock.unlock()
            removed(ids)
        }
    }

    // only for tests, whose windows belong to a second copy of this app
    var listsItself = false
    func desktopSwitched() {
        stayAlert()
        queue.async {
            self.switchedAt = CACurrentMediaTime()
            self.overdue = true
            self.scan()
        }
    }

    /// Finds out what is on every desktop. Takes about a millisecond, so once a second is plenty unless something
    /// changed.
    private func survey() {
        let all = Desktops.list(), showing = Set(all.filter { $0.showing }.map { $0.id })
        if let old = desktops, Set(old.filter { $0.showing }.map { $0.id }) != showing {
            switchedAt = CACurrentMediaTime()
        }
        placed = [:]
        var order: [CGWindowID] = [], spare: [CGWindowID: [UInt64]] = [:]
        for d in all {
            let visible = Desktops.windows(on: d.id)
            for w in visible {
                if placed[w] == nil { order.append(w) }
                placed[w, default: []].append(d.id)
            }
            for w in Set(Desktops.windows(on: d.id, all: true)).subtracting(visible) {
                spare[w, default: []].append(d.id)
            }
        }
        for w in placed.keys { spare[w] = nil }
        everything = describe(order)
        let extra = describe(Array(spare.keys)).filter {
            $0.layer == 0 && $0.frame.width >= 100 && $0.frame.height >= 50 && appName($0.pid) != nil
        }
        checkMinimised(extra)
        if all != desktops {
            desktops = all
            onDesktops?(all)
        }
        let list = WindowTracker.summary(
            everything + extra.filter { minimised[$0.wid]?.yes == true }, on: placed.merging(spare) { a, _ in a },
            minimised: Set(extra.map { $0.wid })
        ) { self.appName($0) }
        if list != items {
            items = list
            onList?(list)
        }
    }
    private func appName(_ pid: pid_t) -> String? {  // nil for anything that isn't an ordinary app
        if let n = names[pid] { return n.isEmpty ? nil : n }
        if names.count > 500 { names = [:] }
        let a = NSRunningApplication(processIdentifier: pid),
            id =
                a?.activationPolicy == .regular && (listsItself || a?.bundleIdentifier != Bundle.main.bundleIdentifier)
                ? a?.bundleIdentifier ?? "" : ""
        if !id.isEmpty || a?.isFinishedLaunching == true { names[pid] = id }
        return id.isEmpty ? nil : id
    }
    /// Windows that belong to a desktop but can't be seen there are minimised, background tabs or leftovers. Only
    /// the app knows which, so ask once and remember.
    private func checkMinimised(_ extra: [Seen]) {
        let ids = Set(extra.map { $0.wid })
        minimised = minimised.filter { ids.contains($0.key) }
        for (pid, group) in Dictionary(
            grouping: extra.filter { minimised[$0.wid].map { !$0.yes && $0.tries < 3 } ?? true }, by: { $0.pid })
        {
            var have: [CGWindowID: AXUIElement] = [:]
            for e in AX.elements(AX.app(pid), kAXWindowsAttribute) { if let i = AX.windowID(e) { have[i] = e } }
            let missing = Set(group.map { $0.wid }).subtracting(have.keys)
            if !missing.isEmpty { have.merge(AX.find(missing, of: pid)) { a, _ in a } }
            for s in group {
                minimised[s.wid] = (
                    have[s.wid].map { AX.bool($0, kAXMinimizedAttribute) } ?? false, (minimised[s.wid]?.tries ?? 0) + 1
                )
            }
        }
    }
    /// The list for the PC: ordinary windows only, in an order that doesn't change when you switch between them.
    static func summary(_ all: [Seen], on: [CGWindowID: [UInt64]], minimised: Set<CGWindowID>, app: (pid_t) -> String?)
        -> [WindowItem]
    {
        let real = all.filter { $0.layer == 0 && $0.frame.width >= 100 && $0.frame.height >= 50 }
        return real.compactMap { s in
            guard let id = app(s.pid) else { return nil }
            // a sheet has no title and sits inside the window it belongs to
            if s.name.isEmpty
                && real.contains(where: {
                    $0.pid == s.pid && $0.wid != s.wid && !$0.name.isEmpty
                        && $0.frame.insetBy(dx: -2, dy: -2).contains(s.frame)
                })
            {
                return nil
            }
            return WindowItem(
                wid: s.wid, app: id, title: s.name, minimised: minimised.contains(s.wid), on: on[s.wid] ?? [])
        }.sorted { $0.wid < $1.wid }
    }

    private func scan() {
        if apps.isEmpty && panel == nil {
            if overdue || CACurrentMediaTime() - refreshedAt >= 0.95 {
                overdue = false
                refreshedAt = CACurrentMediaTime()
                survey()
            }
            return
        }
        var pids: [pid_t: String] = [:]
        for a in apps {
            for r in NSRunningApplication.runningApplications(withBundleIdentifier: a)
            where r.processIdentifier != getpid() { pids[r.processIdentifier] = a }
        }
        lock.lock()
        let before = known
        var ax = elements
        lock.unlock()
        let seen = onScreenWindows().filter {
            (pids[$0.pid] != nil && $0.layer >= 0 && $0.layer < 1000) || isPanel($0, before)
        }

        // Ask the apps about their windows only when something is new or missing, and once a second to catch changes.
        let onScreen = Set(seen.map { $0.wid })
        let hasNew = seen.contains(where: { before[$0.wid] == nil })
        let hasMissing = before.keys.contains(where: { !onScreen.contains($0) && !away.contains($0) })
        let refresh = overdue || CACurrentMediaTime() - refreshedAt >= 0.95 || hasNew || hasMissing
        if refresh {
            overdue = false
            refreshedAt = CACurrentMediaTime()
            survey()
        }
        let canAsk = !hasNew || AXIsProcessTrusted()
        if refresh {
            let old = ax
            ax = [:]
            for pid in pids.keys {
                for e in AX.elements(AX.app(pid), kAXWindowsAttribute) { if let id = AX.windowID(e) { ax[id] = e } }
            }
            listed = Set(ax.keys)
            // apps only list their windows on the showing desktop
            ax.merge(old) { new, _ in new }
        }
        var now: [CGWindowID: WindowInfo] = [:]
        for s in seen {
            let app = pids[s.pid] ?? ""
            if isPanel(s, before) {
                // What it shows can grow and shrink inside a much larger window, so keep measuring.
                let t = CACurrentMediaTime()
                if t - (measuredAt[s.wid] ?? 0) > 0.6 {
                    measuredAt[s.wid] = t
                    measure(s.wid, tries: margins[s.wid] == nil ? 25 : 0, settled: true)
                }
                guard let m = margins[s.wid] else { continue }
                if var w = before[s.wid] {
                    w.margins = m
                    w.frame = m.visible(s.frame)
                    now[s.wid] = w
                    continue
                }
                if panel?.root == 0 { panel?.root = s.wid }
                let root = panel?.root ?? 0
                now[s.wid] = WindowInfo(
                    wid: s.wid, pid: s.pid, app: MenuBar.app, title: "", kind: 2, flags: 0,
                    parent: root == s.wid ? 0 : root, frame: m.visible(s.frame), margins: m)
                continue
            }
            if var w = before[s.wid] {
                if w.kind == 2 { w.margins = margins[s.wid] ?? .zero }
                w.frame = w.margins.visible(s.frame)
                if w.kind != 2 {
                    if !s.name.isEmpty { w.title = s.name }
                    if refresh, let e = ax[s.wid] { w.flags = WindowTracker.flags(e) }
                }
                now[s.wid] = w
                continue
            }
            // Newer macOS draws a window's red, yellow and green buttons in a tiny window of their own. The PC has
            // its own buttons.
            if s.layer == 0 && s.frame.width <= 90 && s.frame.height <= 30 && ax[s.wid] == nil,
                seen.contains(where: {
                    $0.pid == s.pid && $0.layer == 0 && $0.frame.width > 120 && $0.frame.contains(s.frame)
                        && s.frame.minX - $0.frame.minX < 40 && s.frame.minY - $0.frame.minY < 40
                })
            {
                continue
            }
            let front = frontWindow(of: s.pid, before, onScreen)
            if let e = ax[s.wid] {
                let sub = AX.string(e, kAXSubroleAttribute) ?? ""
                let dialog = sub == kAXDialogSubrole || sub == kAXSystemDialogSubrole || AX.bool(e, kAXModalAttribute)
                let title = s.name.isEmpty ? (AX.string(e, kAXTitleAttribute) ?? "") : s.name
                now[s.wid] = WindowInfo(
                    wid: s.wid, pid: s.pid, app: app, title: title, kind: dialog && front != 0 ? 1 : 0,
                    flags: WindowTracker.flags(e), parent: dialog ? front : 0, frame: s.frame)
            } else if s.layer == 0 && !canAsk {
                // Without the Accessibility permission the app cannot be asked about its windows. Still show them,
                // to look at only.
                now[s.wid] = WindowInfo(
                    wid: s.wid, pid: s.pid, app: app, title: s.name, kind: 0, flags: 0, parent: 0, frame: s.frame)
            } else {
                // Menus, tooltips and sheets are not in the app's window list. Give ordinary-level ones a moment,
                // in case the list is just late.
                waiting[s.wid, default: 0] += 1
                if front != 0 && (s.layer > 0 || waiting[s.wid]! >= 3) {
                    guard let m = margins[s.wid] else {
                        measure(s.wid, tries: 6)
                        continue
                    }
                    now[s.wid] = WindowInfo(
                        wid: s.wid, pid: s.pid, app: app, title: "", kind: 2, flags: 0, parent: front,
                        frame: m.visible(s.frame), margins: m)
                }
            }
        }
        if refresh {
            addAway(pids, before, onScreen, &ax, &now)
        } else {
            for id in away { if let w = before[id], now[id] == nil { now[id] = w } }
        }
        // Minimised or hidden windows leave the screen but still belong to the app: keep them.
        // while the desktops slide past, a window can be nowhere for a moment
        let justSwitched = CACurrentMediaTime() - switchedAt < 1.5
        for (id, w) in before where now[id] == nil && w.kind != 2 && pids[w.pid] != nil {
            if listed.contains(id) || justSwitched
                || ax[id].map({
                    AX.bool($0, kAXMinimizedAttribute)
                        || (AX.string($0, kAXRoleAttribute) != nil
                            && NSRunningApplication(processIdentifier: w.pid)?.isHidden == true)
                }) == true
            {
                now[id] = w
            }
        }
        if refresh { away = Set(now.keys).subtracting(onScreen) }
        waiting = waiting.filter { onScreen.contains($0.key) && now[$0.key] == nil }

        margins = margins.filter { onScreen.contains($0.key) }
        lock.lock()
        found = found.filter { onScreen.contains($0.key) }
        known = now
        elements = ax.filter { now[$0.key] != nil }
        lock.unlock()
        measuredAt = measuredAt.filter { onScreen.contains($0.key) }
        if let p = panel {
            if p.root != 0 ? !now.values.contains(where: { $0.app == MenuBar.app }) : CACurrentMediaTime() > p.until {
                panel = nil
                onPanelGone?()
            }
        }
        if before != now { stayAlert() }
        for (id, _) in before where now[id] == nil { onGone?(id) }
        for w in now.values.sorted(by: { ($0.kind, $0.wid) < ($1.kind, $1.wid) }) {
            if let old = before[w.wid] { if old != w { onUpdate?(old, w) } } else { onOpen?(w) }
        }
    }
    /// The watched apps' windows on desktops that aren't showing.
    private func addAway(
        _ pids: [pid_t: String], _ before: [CGWindowID: WindowInfo], _ onScreen: Set<CGWindowID>,
        _ ax: inout [CGWindowID: AXUIElement], _ now: inout [CGWindowID: WindowInfo]
    ) {
        let showing = Set((desktops ?? []).filter { $0.showing }.map { $0.id }), t = CACurrentMediaTime()
        let there = everything.filter {
            pids[$0.pid] != nil && $0.layer == 0 && !onScreen.contains($0.wid) && now[$0.wid] == nil
                && $0.frame.width >= 100 && $0.frame.height >= 50 && showing.isDisjoint(with: placed[$0.wid] ?? [])
                && (everyDesktop || before[$0.wid] != nil)
        }
        // Finding their controls takes a few milliseconds an app, so only for new ones, and only a few times.
        let look = there.filter {
            ax[$0.wid] == nil && (searched[$0.wid].map { $0.tries < 3 && t - $0.at > 5 } ?? true)
        }
        for (pid, group) in Dictionary(grouping: look, by: { $0.pid }) {
            ax.merge(AX.find(Set(group.map { $0.wid }), of: pid)) { a, _ in a }
            for s in group { searched[s.wid] = ((searched[s.wid]?.tries ?? 0) + 1, t) }
        }
        if searched.count > 500 { searched = [:] }
        for s in there {
            if var w = before[s.wid] {
                if w.kind == 2 { continue }
                w.frame = s.frame
                if !s.name.isEmpty { w.title = s.name }
                if let e = ax[s.wid] { w.flags = WindowTracker.flags(e) }
                now[s.wid] = w
                continue
            }
            let e = ax[s.wid], title = s.name.isEmpty ? e.flatMap { AX.string($0, kAXTitleAttribute) } ?? "" : s.name
            if e == nil && title.isEmpty { continue }  // probably a sheet
            // until its desktop has been visited, some apps' windows can't be asked: then assume an ordinary one
            now[s.wid] = WindowInfo(
                wid: s.wid, pid: s.pid, app: pids[s.pid] ?? "", title: title, kind: 0,
                flags: e.map { WindowTracker.flags($0) } ?? 3, parent: 0, frame: s.frame)
        }
    }
    /// The app's main window that a new dialog or menu belongs to; 0 if it has none.
    private func frontWindow(of pid: pid_t, _ windows: [CGWindowID: WindowInfo], _ onScreen: Set<CGWindowID>)
        -> CGWindowID
    {
        if let f = lastFocus[pid], onScreen.contains(f), let w = windows[f], w.kind == 0 { return f }
        for w in windows.values where w.pid == pid && w.kind == 0 && onScreen.contains(w.wid) { return w.wid }
        return 0
    }
    private static func flags(_ e: AXUIElement) -> UInt8 {
        (AX.settable(e, kAXSizeAttribute) ? 1 : 0) | (AX.element(e, kAXCloseButtonAttribute) != nil ? 2 : 0)
    }

    // MARK: acting on windows

    func bringToFront(_ wid: CGWindowID) {
        guard let w = info(wid), w.kind != 2 else { return }
        queue.async { self.lastFocus[w.pid] = wid }
        if Desktops.isAway(wid) {
            Desktops.bringForward(wid, of: w.pid)
            if let e = element(wid) {
                AXUIElementPerformAction(e, kAXRaiseAction as CFString)
                AX.set(e, kAXMainAttribute, kCFBooleanTrue)
            }
            return
        }
        guard let e = element(wid) else { return }
        if AX.bool(e, kAXMinimizedAttribute) { AX.set(e, kAXMinimizedAttribute, kCFBooleanFalse) }
        AX.set(AX.app(w.pid), kAXFrontmostAttribute, kCFBooleanTrue)
        AXUIElementPerformAction(e, kAXRaiseAction as CFString)
        AX.set(e, kAXMainAttribute, kCFBooleanTrue)
    }
    /// A minimised window the PC picked from its list but has never shown: take it out of the Dock. The next look
    /// then finds it like any new window.
    func reveal(_ wid: CGWindowID) {
        stayAlert()
        queue.async {
            guard self.items?.contains(where: { $0.wid == wid && $0.minimised }) == true, let s = describe([wid]).first
            else { return }
            guard
                let e = AX.elements(AX.app(s.pid), kAXWindowsAttribute).first(where: { AX.windowID($0) == wid })
                    ?? AX.find([wid], of: s.pid)[wid]
            else { return }
            AX.set(e, kAXMinimizedAttribute, kCFBooleanFalse)
            AXUIElementPerformAction(e, kAXRaiseAction as CFString)
            self.minimised[wid] = nil
            self.overdue = true
        }
    }
    func hasKeyboard(_ wid: CGWindowID, _ pid: pid_t) -> Bool {
        AX.element(AX.app(pid), kAXFocusedWindowAttribute).flatMap { AX.windowID($0) } == wid
    }
    func hasWindow(_ pid: pid_t) -> Bool {
        onScreenWindows().contains { $0.pid == pid && $0.layer == 0 && $0.frame.width >= 100 && $0.frame.height >= 50 }
    }
    func isOnScreen(_ wid: CGWindowID) -> Bool { onScreenWindows().contains { $0.wid == wid } }
    /// True once this window is the one that would receive a click at `point`.
    /// Layers from 20 up belong to the Dock, menu bar and overlays; the Dock's covers the whole screen but lets
    /// clicks through.
    func isOnTop(_ wid: CGWindowID, at point: CGPoint) -> Bool {
        guard let me = info(wid) else { return false }
        let hit = onScreenWindows().first { w in
            guard w.layer < 20 || w.pid == me.pid else { return false }
            // clicks pass through a menu's invisible margin
            if let k = info(w.wid), k.kind == 2 { return k.frame.contains(point) }
            return w.frame.contains(point)
        }
        return hit?.wid == wid
    }

    /// Resizes within what fits on the Mac's screen, moving the window if it would hang off the edge (clicks need
    /// it on screen).
    func resize(_ wid: CGWindowID, to size: CGSize) {
        guard let w = info(wid), w.kind != 2, w.flags & 1 != 0, let e = element(wid) else { return }
        var area = CGRect(x: 0, y: 25, width: 1440, height: 800)
        DispatchQueue.main.sync {
            let top = NSScreen.screens.first?.frame.maxY ?? 0
            // NSScreen counts up from the bottom; windows count down from the top.
            let areas = NSScreen.screens.map { s in
                CGRect(
                    x: s.visibleFrame.minX, y: top - s.visibleFrame.maxY, width: s.visibleFrame.width,
                    height: s.visibleFrame.height)
            }
            func shared(_ r: CGRect) -> CGFloat {
                let i = r.intersection(w.frame)
                return i.isNull ? 0 : i.width * i.height
            }
            if let best = areas.max(by: { shared($0) < shared($1) }) { area = best }
        }
        let want = CGSize(width: min(max(size.width, 80), area.width), height: min(max(size.height, 60), area.height))
        var origin = w.frame.origin
        origin.x = max(area.minX, min(origin.x, area.maxX - want.width))
        origin.y = max(area.minY, min(origin.y, area.maxY - want.height))
        if origin != w.frame.origin { AX.setPosition(e, origin) }
        AX.setSize(e, want)
        scanSoon()
    }
    func close(_ wid: CGWindowID) {
        guard let e = element(wid), let button = AX.element(e, kAXCloseButtonAttribute) else { return }
        AX.press(button)
        scanSoon()
    }
}
