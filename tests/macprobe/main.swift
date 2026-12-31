// Checks that need no macOS permissions. Built with the app's own sources in place of its main.swift.
//   probe apps            lists the apps and draws every icon
//   probe video <folder>  encodes a moving test picture with this Mac's encoder, for the PC's decoder to play (tests/data)
import AppKit
import VideoToolbox

func picture(_ w: Int, _ h: Int, _ tick: Int) -> CVPixelBuffer {
    let attrs = [kCVPixelBufferIOSurfacePropertiesKey as String: [:] as [String: Any]] as CFDictionary
    var rgb: CVPixelBuffer?, yuv: CVPixelBuffer?
    CVPixelBufferCreate(nil, w, h, kCVPixelFormatType_32BGRA, attrs, &rgb)
    CVPixelBufferCreate(nil, w, h, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, attrs, &yuv)
    CVPixelBufferLockBaseAddress(rgb!, [])
    let c = CGContext(data: CVPixelBufferGetBaseAddress(rgb!), width: w, height: h, bitsPerComponent: 8, bytesPerRow: CVPixelBufferGetBytesPerRow(rgb!), space: CGColorSpace(name: CGColorSpace.sRGB)!,
                      bitmapInfo: CGImageAlphaInfo.premultipliedFirst.rawValue | CGBitmapInfo.byteOrder32Little.rawValue)!
    c.translateBy(x: 0, y: CGFloat(h)); c.scaleBy(x: 1, y: -1)
    func box(_ x: Int, _ y: Int, _ bw: Int, _ bh: Int, _ r: CGFloat, _ g: CGFloat, _ b: CGFloat) {
        c.setFillColor(CGColor(srgbRed: r / 255, green: g / 255, blue: b / 255, alpha: 1)); c.fill(CGRect(x: x, y: y, width: bw, height: bh))
    }
    box(0, 0, w, h, 255, 255, 255)
    for i in 0..<60 { box(60, 80 + i * 6, 300 + (i * 37) % 200, 2, 40, 40, 40) }          // fine lines, like text
    box(0, 0, 40, 40, 220, 30, 30); box(w - 40, 0, 40, 40, 30, 170, 60); box(0, h - 40, 40, 40, 30, 60, 220); box(w - 40, h - 40, 40, 40, 240, 200, 30)
    box(60 + (tick * 7) % 300, 200, 60, 60, 20, 120, 240)
    CVPixelBufferUnlockBaseAddress(rgb!, [])
    var t: VTPixelTransferSession?
    VTPixelTransferSessionCreate(allocator: nil, pixelTransferSessionOut: &t)
    VTSessionSetProperty(t!, key: kVTPixelTransferPropertyKey_DestinationYCbCrMatrix, value: kCVImageBufferYCbCrMatrix_ITU_R_709_2)
    VTPixelTransferSessionTransferImage(t!, from: rgb!, to: yuv!)
    return yuv!
}

let args = CommandLine.arguments
if args.count == 2 && args[1] == "apps" {
    let t = Date(), apps = AppCatalog.list(), listed = Date()
    var bad: [String] = [], bytes = 0
    for a in apps { if let p = AppCatalog.iconPNG(a.url) { bytes += p.count } else { bad.append(a.name) } }
    print("apps \(apps.count), running \(apps.filter { $0.running }.count), listed in \(Int(listed.timeIntervalSince(t) * 1000)) ms, icons in \(Int(Date().timeIntervalSince(listed) * 1000)) ms, \(bytes / 1024) KB, icons failed: \(bad)")
    print("missing names: \(apps.filter { $0.name.isEmpty || $0.name.contains("/") }.count), Calculator: \(apps.contains { $0.id == "com.apple.calculator" }), Finder: \(apps.contains { $0.id == "com.apple.finder" }), Safari: \(apps.contains { $0.id == "com.apple.Safari" })")
} else if args.count == 3 && args[1] == "video" {
    for (w, h) in [(800, 600), (1000, 700), (900, 602)] {
        let lock = NSLock()
        var out = Data(), sizes: [Int] = [], keys = 0, late = 0.0, sent = 0.0
        let e = try Encoder(width: w, height: h, fps: 60) { d, key in
            lock.lock(); defer { lock.unlock() }
            out.append(Writer().u32(UInt32(d.count)).flag(key).raw(d).data); sizes.append(d.count); keys += key ? 1 : 0; late = max(late, CACurrentMediaTime() - sent)
        }
        for i in 0..<40 {
            let p = picture(w, h, i)
            lock.lock(); sent = CACurrentMediaTime(); lock.unlock()
            e.encode(p, keyframe: i == 0 || i == 25); usleep(16_000)
        }
        usleep(300_000)
        lock.lock()
        try out.write(to: URL(fileURLWithPath: args[2]).appendingPathComponent("mac_\(w)x\(h).bin"))
        print("\(w)x\(h): \(sizes.count) of 40 frames, \(keys) keyframes, first \(sizes.first ?? 0) bytes, largest later \(sizes.dropFirst().max() ?? 0), slowest \(Int(late * 1000)) ms")
        lock.unlock()
    }
} else { print("usage: probe apps | probe video <folder>") }
