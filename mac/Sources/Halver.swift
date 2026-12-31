// Exact 2:1 shrinking for Retina windows shown on an ordinary PC screen. macOS's own scaler blurs even at exactly
// half size.
import CoreVideo

struct Picture: Equatable {
    var capture: CGSize  // pixels asked of macOS
    var half: Bool  // then averaged 2x2
    var shown: CGSize  // what the PC should show; can be odd
    var from = CGPoint.zero  // where in the window the picture starts, in points
    var cut = false  // the window has invisible margins to leave out
    var clear = false  // see-through parts come out black instead of white

    /// `scale` is PC pixels per point, `native` is how many the Mac draws.
    init(points: CGSize, scale: CGFloat, native: CGFloat) {
        // H.264 decoders stop at 4096 x 2304.
        func fits(_ s: CGSize) -> Bool { s.width <= 4096 && s.height <= 2304 }
        func px(_ s: CGFloat) -> CGSize {
            CGSize(width: max(16, (points.width * s).rounded()), height: max(16, (points.height * s).rounded()))
        }
        half = native >= 2 && (scale * 2 <= native + 0.01 || !fits(px(native)))
        capture = px(native)
        shown = half ? px(native / 2) : capture
        // an enormous window: let macOS shrink it, and the PC enlarge it
        if !fits(shown) {
            let k = min(4096 / (points.width * native), 2304 / (points.height * native))
            half = false
            capture = px(native * k)
            shown = capture
        }
    }
    /// Video needs even sizes: round up and leave a spare row or column, which the PC does not show.
    static func coded(_ v: CGFloat) -> Int { (Int(v) + 1) & ~1 }
}

final class Halver {
    private var pool: CVPixelBufferPool?, w = 0, h = 0

    func half(_ src: CVPixelBuffer) -> CVPixelBuffer? {
        let sw = CVPixelBufferGetWidth(src), sh = CVPixelBufferGetHeight(src), tw = Picture.coded(CGFloat(sw / 2)),
            th = Picture.coded(CGFloat(sh / 2))
        if pool == nil || w != tw || h != th {
            let a: [String: Any] = [
                kCVPixelBufferWidthKey as String: tw, kCVPixelBufferHeightKey as String: th,
                kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                kCVPixelBufferIOSurfacePropertiesKey as String: [:] as [String: Any],
            ]
            pool = nil
            CVPixelBufferPoolCreate(nil, nil, a as CFDictionary, &pool)
            w = tw
            h = th
        }
        var out: CVPixelBuffer?
        guard let p = pool, CVPixelBufferPoolCreatePixelBuffer(nil, p, &out) == kCVReturnSuccess, let dst = out else {
            return nil
        }
        CVPixelBufferLockBaseAddress(src, .readOnly)
        CVPixelBufferLockBaseAddress(dst, [])
        defer {
            CVPixelBufferUnlockBaseAddress(dst, [])
            CVPixelBufferUnlockBaseAddress(src, .readOnly)
        }
        for plane in 0..<2 {
            guard let s0 = CVPixelBufferGetBaseAddressOfPlane(src, plane)?.assumingMemoryBound(to: UInt8.self),
                let d0 = CVPixelBufferGetBaseAddressOfPlane(dst, plane)?.assumingMemoryBound(to: UInt8.self)
            else { return nil }
            // the colour plane holds pairs
            let ss = CVPixelBufferGetBytesPerRowOfPlane(src, plane),
                ds = CVPixelBufferGetBytesPerRowOfPlane(dst, plane), step = plane + 1
            let pw = CVPixelBufferGetWidthOfPlane(src, plane), ph = CVPixelBufferGetHeightOfPlane(src, plane),
                dw = CVPixelBufferGetWidthOfPlane(dst, plane), dh = CVPixelBufferGetHeightOfPlane(dst, plane)
            for y in 0..<dh {
                let y0 = min(2 * y, ph - 1), y1 = min(2 * y + 1, ph - 1), a = s0 + y0 * ss, b = s0 + y1 * ss,
                    d = d0 + y * ds, n = min(dw, pw / 2)
                if step == 1 {
                    for x in 0..<n {
                        d[x] = UInt8(
                            truncatingIfNeeded: (UInt16(a[2 &* x]) &+ UInt16(a[2 &* x &+ 1]) &+ UInt16(b[2 &* x])
                                &+ UInt16(b[2 &* x &+ 1]) &+ 2) >> 2)
                    }
                } else {
                    for x in 0..<n {
                        for c in 0..<2 {
                            d[2 &* x &+ c] = UInt8(
                                truncatingIfNeeded: (UInt16(a[4 &* x &+ c]) &+ UInt16(a[4 &* x &+ 2 &+ c])
                                    &+ UInt16(b[4 &* x &+ c]) &+ UInt16(b[4 &* x &+ 2 &+ c]) &+ 2) >> 2)
                        }
                    }
                }
                // the spare column repeats its neighbour
                for x in n..<max(n, dw) { for c in 0..<step { d[step * x + c] = d[step * max(0, n - 1) + c] } }
            }
        }
        CVBufferPropagateAttachments(src, dst)
        return dst
    }
}
