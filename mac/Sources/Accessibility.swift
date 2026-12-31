// Small helpers over macOS Accessibility, which is how Porthole resizes, raises and closes other apps' windows.
import AppKit
import ApplicationServices

// Not in Apple's public headers, but long-standing and widely used: the window number behind an accessibility
// element.
@_silgen_name("_AXUIElementGetWindow")
private func _AXUIElementGetWindow(_ element: AXUIElement, _ id: UnsafeMutablePointer<CGWindowID>) -> AXError

// The same: an accessibility element from an app's own numbering. Apps only list their windows on the showing
// desktop; this finds the others.
@_silgen_name("_AXUIElementCreateWithRemoteToken")
private func _AXUIElementCreateWithRemoteToken(_ token: CFData) -> Unmanaged<AXUIElement>?

enum AX {
    static func find(_ wanted: Set<CGWindowID>, of pid: pid_t) -> [CGWindowID: AXUIElement] {
        var out: [CGWindowID: AXUIElement] = [:]
        let end = Date().addingTimeInterval(0.08)
        for n in 0..<1000 {
            if out.count == wanted.count || Date() > end { break }
            var token = Data(count: 20)
            token.withUnsafeMutableBytes { b in
                b.storeBytes(of: pid, toByteOffset: 0, as: Int32.self)
                b.storeBytes(of: 0x636F636F, toByteOffset: 8, as: Int32.self)
                b.storeBytes(of: UInt64(n), toByteOffset: 12, as: UInt64.self)
            }
            guard let e = _AXUIElementCreateWithRemoteToken(token as CFData)?.takeRetainedValue() else { continue }
            AXUIElementSetMessagingTimeout(e, 0.1)
            var role: CFTypeRef?
            let r = AXUIElementCopyAttributeValue(e, kAXRoleAttribute as CFString, &role)
            if r == .cannotComplete { break }  // the app isn't answering
            guard r == .success, role as? String == kAXWindowRole, let id = windowID(e), wanted.contains(id) else {
                continue
            }
            AXUIElementSetMessagingTimeout(e, 0.5)
            out[id] = e
        }
        return out
    }
    static func app(_ pid: pid_t) -> AXUIElement {
        let e = AXUIElementCreateApplication(pid)
        AXUIElementSetMessagingTimeout(e, 0.5)  // a frozen app must not freeze Porthole
        return e
    }
    static func value(_ e: AXUIElement, _ name: String) -> CFTypeRef? {
        var v: CFTypeRef?
        return AXUIElementCopyAttributeValue(e, name as CFString, &v) == .success ? v : nil
    }
    static func string(_ e: AXUIElement, _ name: String) -> String? { value(e, name) as? String }
    static func bool(_ e: AXUIElement, _ name: String) -> Bool { (value(e, name) as? Bool) ?? false }
    static func element(_ e: AXUIElement, _ name: String) -> AXUIElement? {
        guard let v = value(e, name), CFGetTypeID(v) == AXUIElementGetTypeID() else { return nil }
        return (v as! AXUIElement)
    }
    static func elements(_ e: AXUIElement, _ name: String) -> [AXUIElement] { (value(e, name) as? [AXUIElement]) ?? [] }
    static func settable(_ e: AXUIElement, _ name: String) -> Bool {
        var b: DarwinBoolean = false
        return AXUIElementIsAttributeSettable(e, name as CFString, &b) == .success && b.boolValue
    }
    @discardableResult static func set(_ e: AXUIElement, _ name: String, _ v: CFTypeRef) -> Bool {
        AXUIElementSetAttributeValue(e, name as CFString, v) == .success
    }
    static func setSize(_ e: AXUIElement, _ size: CGSize) {
        var s = size
        if let v = AXValueCreate(.cgSize, &s) { set(e, kAXSizeAttribute, v) }
    }
    static func setPosition(_ e: AXUIElement, _ point: CGPoint) {
        var p = point
        if let v = AXValueCreate(.cgPoint, &p) { set(e, kAXPositionAttribute, v) }
    }
    @discardableResult static func press(_ e: AXUIElement) -> Bool {
        AXUIElementPerformAction(e, kAXPressAction as CFString) == .success
    }
    static func windowID(_ e: AXUIElement) -> CGWindowID? {
        var id: CGWindowID = 0
        return _AXUIElementGetWindow(e, &id) == .success && id != 0 ? id : nil
    }
}
