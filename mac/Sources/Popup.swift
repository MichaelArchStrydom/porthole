// Menus and other pop-ups sit in a larger, invisible window that leaves room for their shadow. This finds the part
// you can see.
import AppKit
@preconcurrency import ScreenCaptureKit

struct Margins: Equatable {
    // radius of the rounded corners
    var left: CGFloat = 0, top: CGFloat = 0, right: CGFloat = 0, bottom: CGFloat = 0, radius: CGFloat = 0
    // loose tiles on a dark backdrop, like Control Centre: filled in with white, as menus are, they couldn't be read
    var glass = false
    static let zero = Margins()
    func visible(_ f: CGRect) -> CGRect {
        CGRect(
            x: f.minX + left, y: f.minY + top, width: max(8, f.width - left - right),
            height: max(8, f.height - top - bottom))
    }
}

enum Popup {
    /// nil while there is nothing solid to see yet, such as during a fade-in.
    static func measure(_ wid: CGWindowID) async -> (Margins, SCWindow)? {
        guard let all = try? await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: true),
            let w = all.windows.first(where: { $0.windowID == wid })
        else { return nil }
        let filter = SCContentFilter(desktopIndependentWindow: w), d = CGFloat(filter.pointPixelScale),
            c = SCStreamConfiguration()
        c.width = Int((w.frame.width * d).rounded())
        c.height = Int((w.frame.height * d).rounded())
        c.pixelFormat = kCVPixelFormatType_32BGRA
        c.showsCursor = false
        c.shouldBeOpaque = false
        c.ignoreShadowsSingleWindow = true
        c.scalesToFit = false
        if #available(macOS 14.2, *) { c.includeChildWindows = false }
        guard let sample = try? await SCScreenshotManager.captureSampleBuffer(contentFilter: filter, configuration: c),
            let image = CMSampleBufferGetImageBuffer(sample)
        else { return nil }
        CVPixelBufferLockBaseAddress(image, .readOnly)
        defer { CVPixelBufferUnlockBaseAddress(image, .readOnly) }
        guard let p = CVPixelBufferGetBaseAddress(image)?.assumingMemoryBound(to: UInt8.self) else { return nil }
        let m = find(p, CVPixelBufferGetWidth(image), CVPixelBufferGetHeight(image), CVPixelBufferGetBytesPerRow(image))
        return m.map {
            (
                Margins(
                    left: ($0.left / d).rounded(), top: ($0.top / d).rounded(), right: ($0.right / d).rounded(),
                    bottom: ($0.bottom / d).rounded(), radius: ($0.radius / d).rounded(), glass: $0.glass), w
            )
        }
    }
    /// The solid part of a BGRA picture, in pixels. A shadow is far more see-through than 110 out of 255; a menu's
    /// edge is not.
    static func find(_ p: UnsafePointer<UInt8>, _ w: Int, _ h: Int, _ row: Int) -> Margins? {
        func solid(_ x: Int, _ y: Int) -> Bool { p[y * row + x * 4 + 3] >= 110 }
        var x0 = w, x1 = -1, y0 = h, y1 = -1, black = 0
        for y in 0..<h {
            for x in 0..<w where solid(x, y) {
                x0 = min(x0, x)
                x1 = max(x1, x)
                y0 = min(y0, y)
                y1 = y
                let q = y * row + x * 4
                if p[q + 3] > 250 && max(p[q], p[q + 1], p[q + 2]) < 6 { black += 1 }
            }
        }
        if x1 - x0 < 8 || y1 - y0 < 8 { return nil }
        // Walking in from the corner along the diagonal meets a circle of radius r after 0.293 r.
        var t = 0
        while t < min(x1 - x0, y1 - y0) / 2 && !solid(x0 + t, y0 + t) { t += 1 }
        return Margins(
            left: CGFloat(x0), top: CGFloat(y0), right: CGFloat(w - 1 - x1), bottom: CGFloat(h - 1 - y1),
            radius: min(CGFloat(t) / 0.293, CGFloat(min(x1 - x0, y1 - y0)) / 2),
            glass: black > (x1 - x0) * (y1 - y0) / 4)
    }
}
