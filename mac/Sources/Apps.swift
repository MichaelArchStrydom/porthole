// The list of apps on this Mac, and their icons.
import AppKit

struct AppEntry {
    let id: String
    let name: String
    let url: URL
    let running: Bool
}

enum AppCatalog {
    static func list() -> [AppEntry] {
        let fm = FileManager.default
        let running = NSWorkspace.shared.runningApplications.filter { $0.activationPolicy == .regular }
        let runningIDs = Set(running.compactMap { $0.bundleIdentifier })
        var urls = running.compactMap { $0.bundleURL }
        let folders = [
            "/Applications", "/Applications/Utilities", "/System/Applications", "/System/Applications/Utilities",
            NSHomeDirectory() + "/Applications",
        ]
        for f in folders {
            let items =
                (try? fm.contentsOfDirectory(
                    at: URL(fileURLWithPath: f), includingPropertiesForKeys: nil, options: [.skipsHiddenFiles])) ?? []
            urls += items.filter { $0.pathExtension == "app" }
        }
        urls.append(URL(fileURLWithPath: "/System/Library/CoreServices/Finder.app"))
        var seen = Set<String>(), out: [AppEntry] = []
        for u in urls {
            guard let id = Bundle(url: u)?.bundleIdentifier, id != Bundle.main.bundleIdentifier,
                seen.insert(id).inserted
            else { continue }
            var name = fm.displayName(atPath: u.path)
            if name.hasSuffix(".app") { name = String(name.dropLast(4)) }
            out.append(AppEntry(id: id, name: name, url: u, running: runningIDs.contains(id)))
        }
        return out
    }
    static func iconPNG(_ url: URL, size: Int = 128) -> Data? {
        let icon = NSWorkspace.shared.icon(forFile: url.path)
        guard
            let rep = NSBitmapImageRep(
                bitmapDataPlanes: nil, pixelsWide: size, pixelsHigh: size, bitsPerSample: 8, samplesPerPixel: 4,
                hasAlpha: true, isPlanar: false,
                colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0),
            let ctx = NSGraphicsContext(bitmapImageRep: rep)
        else { return nil }
        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = ctx
        ctx.imageInterpolation = .high
        icon.draw(in: NSRect(x: 0, y: 0, width: size, height: size), from: .zero, operation: .copy, fraction: 1)
        NSGraphicsContext.restoreGraphicsState()
        return rep.representation(using: .png, properties: [:])
    }
}
