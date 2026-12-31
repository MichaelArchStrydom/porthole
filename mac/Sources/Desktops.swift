// The Mac's desktops ("Spaces") and which windows are on each one. Apple has no official way to ask, so this uses the
// same long-standing functions of macOS that window managers use. If a future macOS drops them, Porthole simply
// sees one desktop.
import AppKit
import ApplicationServices

struct Desktop: Equatable {
    // key stays the same after a restart, so the PC can remember a name for it
    var id: UInt64, key: String
    var showing: Bool, fullScreen: Bool
    // with "Displays have separate Spaces", each display has its own row of desktops
    var group = 0
}

enum Desktops {
    private static let lib = dlopen("/System/Library/PrivateFrameworks/SkyLight.framework/SkyLight", RTLD_LAZY)
    private static func find<T>(_ name: String, _ type: T.Type) -> T? {
        dlsym(lib, name).map { unsafeBitCast($0, to: type) }
    }
    private static let connection: Int32 = find("SLSMainConnectionID", (@convention(c) () -> Int32).self)?() ?? 0
    private static let copyDisplays = find(
        "SLSCopyManagedDisplaySpaces", (@convention(c) (Int32) -> Unmanaged<CFArray>?).self)
    private static let copySpaces = find(
        "SLSCopySpacesForWindows", (@convention(c) (Int32, Int32, CFArray) -> Unmanaged<CFArray>?).self)

    static func list() -> [Desktop] {
        guard let all = copyDisplays?(connection)?.takeRetainedValue() as? [[String: Any]] else { return [] }
        var out: [Desktop] = []
        for (n, d) in all.enumerated() {
            let now = ((d["Current Space"] as? [String: Any])?["id64"] as? NSNumber)?.uint64Value
            for s in d["Spaces"] as? [[String: Any]] ?? [] {
                guard let id = (s["id64"] as? NSNumber)?.uint64Value else { continue }
                let uuid = s["uuid"] as? String ?? ""
                out.append(
                    Desktop(
                        id: id, key: uuid.isEmpty ? "first" : uuid, showing: id == now,
                        fullScreen: (s["type"] as? NSNumber)?.intValue == 4, group: n))
            }
        }
        return out
    }
    /// The desktops a window is on: none if it's minimised or not really a window, several if it's on all of them.
    static func of(_ wid: CGWindowID) -> [UInt64] {
        (copySpaces?(connection, 7, [NSNumber(value: wid)] as CFArray)?.takeRetainedValue() as? [NSNumber] ?? []).map {
            $0.uint64Value
        }
    }
    private static let copyWindows = find(
        "SLSCopyWindowsWithOptionsAndTags",
        (@convention(c) (Int32, UInt32, CFArray, UInt32, UnsafeMutablePointer<UInt64>, UnsafeMutablePointer<UInt64>) ->
            Unmanaged<CFArray>?).self)
    /// The windows you'd see if this desktop were showing. With `all`, also minimised ones, background tabs and
    /// leftovers.
    static func windows(on desktop: UInt64, all: Bool = false) -> [CGWindowID] {
        var set: UInt64 = 0, clear: UInt64 = 0
        return
            (copyWindows?(connection, 0, [NSNumber(value: desktop)] as CFArray, all ? 7 : 2, &set, &clear)?
            .takeRetainedValue() as? [NSNumber] ?? []).map { $0.uint32Value }
    }
    /// Whether a window is on some desktop, but not on one that's showing. Asks macOS right now, as typing in the
    /// wrong window would be bad.
    static func isAway(_ wid: CGWindowID) -> Bool {
        let on = of(wid)
        return !on.isEmpty && !list().contains { $0.showing && on.contains($0.id) }
    }

    // MARK: switching

    private static let setFront = find(
        "_SLPSSetFrontProcessWithOptions",
        (@convention(c) (UnsafeMutablePointer<ProcessSerialNumber>, CGWindowID, UInt32) -> Int32).self)
    private static let postRecord = find(
        "SLPSPostEventRecordTo",
        (@convention(c) (UnsafeMutablePointer<ProcessSerialNumber>, UnsafeMutablePointer<UInt8>) -> Int32).self)
    private static let processFor = dlsym(UnsafeMutableRawPointer(bitPattern: -2), "GetProcessForPID").map {
        unsafeBitCast($0, to: (@convention(c) (pid_t, UnsafeMutablePointer<ProcessSerialNumber>) -> Int32).self)
    }
    /// Makes one particular window the front one, which also takes the Mac to its desktop. Raising it the ordinary
    /// way only works on the showing desktop.
    static func bringForward(_ wid: CGWindowID, of pid: pid_t) {
        var psn = ProcessSerialNumber()
        guard processFor?(pid, &psn) == 0 else { return }
        _ = setFront?(&psn, wid, 0x200)
        // tells the app that this window, rather than its last one, is now in use
        var record = [UInt8](repeating: 0, count: 0xF8)
        record[0x04] = 0xF8
        record[0x3A] = 0x10
        for i in 0x20..<0x30 { record[i] = 0xFF }
        withUnsafeBytes(of: wid.littleEndian) { for i in 0..<4 { record[0x3C + i] = $0[i] } }
        for step in [1, 2] as [UInt8] {
            record[0x08] = step
            _ = postRecord?(&psn, &record)
        }
    }

    /// How many desktops to move, and which way: negative is left. Nil if it isn't in the same row, or doesn't exist.
    static func steps(to id: UInt64, in all: [Desktop]) -> Int? {
        guard let want = all.first(where: { $0.id == id }) else { return nil }
        let row = all.filter { $0.group == want.group }
        guard let a = row.firstIndex(where: { $0.showing }), let b = row.firstIndex(where: { $0.id == id }) else {
            return nil
        }
        return b - a
    }
    private static let keyFor =
        find(
            "SLSGetSymbolicHotKeyValue",
            (@convention(c) (
                Int32, UnsafeMutablePointer<UInt16>, UnsafeMutablePointer<UInt16>, UnsafeMutablePointer<UInt32>
            ) -> Int32).self)
        ?? find(
            "CGSGetSymbolicHotKeyValue",
            (@convention(c) (
                Int32, UnsafeMutablePointer<UInt16>, UnsafeMutablePointer<UInt16>, UnsafeMutablePointer<UInt32>
            ) -> Int32).self)
    private static let keyIsOn = find("SLSIsSymbolicHotKeyEnabled", (@convention(c) (Int32) -> Bool).self)
    // the Mac's own shortcut for this, whatever it's set to
    private static func press(left: Bool) -> Bool {
        let number: Int32 = left ? 79 : 81
        var char: UInt16 = 0, code: UInt16 = 0, mods: UInt32 = 0
        guard keyIsOn?(number) == true, keyFor?(number, &char, &code, &mods) == 0, code != 0xFFFF else { return false }
        for down in [true, false] {
            guard let e = CGEvent(keyboardEventSource: nil, virtualKey: code, keyDown: down) else { return false }
            e.flags = down ? CGEventFlags(rawValue: UInt64(mods)) : []
            e.post(tap: .cghidEventTap)
        }
        return true
    }
    static func isShowing(_ id: UInt64) -> Bool { list().contains { $0.id == id && $0.showing } }
    private static func arrived(_ id: UInt64, _ seconds: Double) -> Bool {
        for _ in 0..<Int(seconds / 0.02) {
            if isShowing(id) { return true }
            usleep(20_000)
        }
        return isShowing(id)
    }
    /// Takes the Mac to a desktop. Waits until it's there, so not for the main thread.
    static func go(to id: UInt64) -> Bool {
        if isShowing(id) { return true }
        let all = list()
        // with several rows, the shortcut moves whichever display the pointer is on
        if Set(all.map { $0.group }).count == 1 {
            for _ in 0..<3 {
                guard let n = steps(to: id, in: list()) else { return false }
                if n == 0 { return true }
                for _ in 0..<abs(n) {
                    if !press(left: n < 0) { break }
                    usleep(60_000)
                }
                if arrived(id, 1.5) { return true }
            }
        }
        for wid in windows(on: id) {  // otherwise go to a window there
            guard let d = (CGWindowListCopyWindowInfo([.optionIncludingWindow], wid) as? [[String: Any]])?.first,
                d[kCGWindowLayer as String] as? Int == 0, let pid = d[kCGWindowOwnerPID as String] as? pid_t,
                of(wid) == [id], NSRunningApplication(processIdentifier: pid)?.activationPolicy == .regular
            else { continue }
            bringForward(wid, of: pid)
            return arrived(id, 1.5)
        }
        return false
    }
    /// Only for Porthole's own test window.
    static func move(_ wid: CGWindowID, to desktop: UInt64) {
        find("SLSMoveWindowsToManagedSpace", (@convention(c) (Int32, CFArray, UInt64) -> Void).self)?(
            connection, [NSNumber(value: wid)] as CFArray, desktop)
    }
}
