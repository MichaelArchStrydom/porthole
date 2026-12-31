// Reads an app's menu bar so the PC can show it as a Windows menu, and presses the item that was picked.
import AppKit

final class MenuReader {
    struct Item { let depth: UInt8, flags: UInt8, title: String, shortcut: String, element: AXUIElement }
    private let queue = DispatchQueue(label: "porthole.menus", qos: .userInitiated)
    private var cache: [String: (serial: UInt32, items: [Item])] = [:], serial: UInt32 = 0

    func read(app: String, done: @escaping (UInt32, [Item]) -> Void) {
        queue.async {
            guard let r = NSRunningApplication.runningApplications(withBundleIdentifier: app).first,
                let bar = AX.element(AX.app(r.processIdentifier), kAXMenuBarAttribute)
            else { return }
            var items: [Item] = []
            let deadline = Date().addingTimeInterval(2)
            // skip the Apple menu
            for top in AX.elements(bar, kAXChildrenAttribute).dropFirst() { self.add(top, 0, &items, deadline) }
            self.serial += 1
            self.cache[app] = (self.serial, items)
            done(self.serial, items)
        }
    }
    func pick(app: String, serial: UInt32, index: Int) {
        queue.async {
            guard let c = self.cache[app], c.serial == serial, c.items.indices.contains(index),
                c.items[index].flags & 8 == 0
            else { return }
            AX.press(c.items[index].element)
        }
    }

    private func add(_ e: AXUIElement, _ depth: UInt8, _ out: inout [Item], _ deadline: Date) {
        if out.count >= 2000 || Date() > deadline { return }
        // one round trip for everything about the item
        let names = [
            kAXTitleAttribute, kAXEnabledAttribute, kAXMenuItemMarkCharAttribute, kAXMenuItemCmdCharAttribute,
            kAXMenuItemCmdModifiersAttribute, kAXChildrenAttribute,
        ]
        var raw: CFArray?
        guard
            AXUIElementCopyMultipleAttributeValues(
                e, names as CFArray, AXCopyMultipleAttributeOptions(rawValue: 0), &raw) == .success,
            let v = raw as? [Any], v.count == names.count
        else { return }
        let title = v[0] as? String ?? "", enabled = (v[1] as? NSNumber)?.boolValue ?? false,
            mark = v[2] as? String ?? ""
        var submenu: [AXUIElement] = []
        if let children = v[5] as? [AXUIElement], let list = children.first {
            submenu = AX.elements(list, kAXChildrenAttribute)
        }
        if title.isEmpty && submenu.isEmpty {
            if depth > 0 { out.append(Item(depth: depth, flags: 4, title: "", shortcut: "", element: e)) }
            return
        }
        var flags: UInt8 = enabled ? 1 : 0
        if !mark.isEmpty { flags |= 2 }
        if !submenu.isEmpty { flags |= 8 }
        out.append(
            Item(
                depth: depth, flags: flags, title: title,
                shortcut: MenuReader.shortcut(v[3] as? String ?? "", (v[4] as? NSNumber)?.intValue ?? 0), element: e))
        if depth < 4 { for c in submenu { add(c, depth + 1, &out, deadline) } }
    }
    static func shortcut(_ key: String, _ modifiers: Int) -> String {
        guard let u = key.unicodeScalars.first, u.value > 32, u.value != 127 else { return "" }
        var s = ""
        if modifiers & 4 != 0 { s += "⌃" }
        if modifiers & 2 != 0 { s += "⌥" }
        if modifiers & 1 != 0 { s += "⇧" }
        if modifiers & 8 == 0 { s += "⌘" }
        return s + key
    }
}
