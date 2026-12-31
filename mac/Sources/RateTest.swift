// `--capturetest rates` : how often the large terminal and browser windows on screen really change, and how many
// pictures are the same as the one before. Looks only.
import AppKit
import CoreMedia
import ScreenCaptureKit

private final class RateCounter: NSObject, SCStreamOutput, @unchecked Sendable {
    var n = 0, same = 0, last: UInt64 = 0, area = 0.0
    func stream(_ s: SCStream, didOutputSampleBuffer b: CMSampleBuffer, of t: SCStreamOutputType) {
        guard let i = CMSampleBufferGetImageBuffer(b),
            let info =
                (CMSampleBufferGetSampleAttachmentsArray(b, createIfNecessary: false) as? [[SCStreamFrameInfo: Any]])?
                .first, info[.status] as? Int == SCFrameStatus.complete.rawValue
        else { return }
        CVPixelBufferLockBaseAddress(i, .readOnly)
        defer { CVPixelBufferUnlockBaseAddress(i, .readOnly) }
        var h: UInt64 = 1469598103934665603
        for p in 0..<2 {
            let a = CVPixelBufferGetBaseAddressOfPlane(i, p)!, r = CVPixelBufferGetBytesPerRowOfPlane(i, p),
                w = CVPixelBufferGetWidthOfPlane(i, p) * (p + 1) / 8

            for y in 0..<CVPixelBufferGetHeightOfPlane(i, p) {
                let q = (a + y * r).assumingMemoryBound(to: UInt64.self)
                for x in 0..<w { h = (h ^ q[x]) &* 1099511628211 }
            }
        }
        n += 1
        if h == last { same += 1 }
        last = h
        if let d = info[.dirtyRects] as? [[String: Any]] {
            area +=
                d.compactMap { CGRect(dictionaryRepresentation: $0 as CFDictionary) }.reduce(0) {
                    $0 + $1.width * $1.height
                } / Double(CVPixelBufferGetWidth(i) * CVPixelBufferGetHeight(i))
        }
    }
}
func runRateTest() async -> String {
    do {
        let all = try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: true).windows.filter
        {
            ["com.googlecode.iterm2", "com.vivaldi.Vivaldi"].contains($0.owningApplication?.bundleIdentifier ?? "")
                && $0.frame.width > 400 && $0.frame.height > 400
        }
        var runs: [(SCWindow, SCStream, RateCounter)] = [], out = ""
        for w in all {
            let c = SCStreamConfiguration()
            c.width = Int(w.frame.width) / 16 * 16
            c.height = Int(w.frame.height) / 2 * 2
            c.pixelFormat = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange
            c.minimumFrameInterval = CMTime(value: 1, timescale: 60)
            c.showsCursor = false
            c.queueDepth = 6
            let o = RateCounter(),
                s = SCStream(filter: SCContentFilter(desktopIndependentWindow: w), configuration: c, delegate: nil)

            try s.addStreamOutput(o, type: .screen, sampleHandlerQueue: DispatchQueue(label: "o"))
            try await s.startCapture()
            runs.append((w, s, o))
        }
        try await Task.sleep(nanoseconds: 1_000_000_000)
        let a = runs.map { ($0.2.n, $0.2.same, $0.2.area) }
        try await Task.sleep(nanoseconds: 5_000_000_000)
        for (i, r) in runs.enumerated() {
            let n = r.2.n - a[i].0
            out +=
                "\(r.0.owningApplication!.applicationName) #\(r.0.windowID) \(Int(r.0.frame.width))x\(Int(r.0.frame.height)): \(Double(n) / 5) pictures/s, identical \(r.2.same - a[i].1), changed area each \(n > 0 ? Int((r.2.area - a[i].2) / Double(n) * 100) : 0)%\n"
        }
        for r in runs { try? await r.1.stopCapture() }
        return out
    } catch { return "FAIL  \(error)" }
}
