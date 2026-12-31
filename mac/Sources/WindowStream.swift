// Captures one window with ScreenCaptureKit and encodes it as H.264 with VideoToolbox.
import CoreMedia
import CoreVideo
import Foundation
import QuartzCore
@preconcurrency import ScreenCaptureKit
import VideoToolbox

final class Encoder {
    let width: Int, height: Int
    private(set) var session: VTCompressionSession?
    private let output: (Data, Bool) -> Void

    init(width: Int, height: Int, fps: Int, output: @escaping (Data, Bool) -> Void) throws {
        self.width = width
        self.height = height
        self.output = output
        var s: VTCompressionSession?
        let status = VTCompressionSessionCreate(
            allocator: nil, width: Int32(width), height: Int32(height), codecType: kCMVideoCodecType_H264,
            encoderSpecification: nil,
            imageBufferAttributes: nil, compressedDataAllocator: nil, outputCallback: nil, refcon: nil,
            compressionSessionOut: &s)
        guard status == noErr, let session = s else { throw PortholeError("video encoder unavailable (\(status))") }
        self.session = session
        func set(_ key: CFString, _ value: CFTypeRef) { VTSessionSetProperty(session, key: key, value: value) }
        set(kVTCompressionPropertyKey_RealTime, kCFBooleanTrue)
        set(kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse)
        set(kVTCompressionPropertyKey_ProfileLevel, kVTProfileLevel_H264_High_AutoLevel)
        // keyframes only when needed
        set(kVTCompressionPropertyKey_MaxKeyFrameInterval, NSNumber(value: 100_000))
        set(kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration, NSNumber(value: 3600))
        set(kVTCompressionPropertyKey_ExpectedFrameRate, NSNumber(value: fps))
        set(kVTCompressionPropertyKey_MaxFrameDelayCount, NSNumber(value: 0))
        set(kVTCompressionPropertyKey_ColorPrimaries, kCMFormatDescriptionColorPrimaries_ITU_R_709_2)
        set(kVTCompressionPropertyKey_TransferFunction, kCMFormatDescriptionTransferFunction_ITU_R_709_2)
        set(kVTCompressionPropertyKey_YCbCrMatrix, kCMFormatDescriptionYCbCrMatrix_ITU_R_709_2)
        quality = 0.85
        VTCompressionSessionPrepareToEncodeFrames(session)
    }
    /// 0 to 1. A fixed quality rather than a fixed data rate, so text is sharp from the first picture. Measured on
    /// text at 1232x984: 0.85 is about 50 dB.
    var quality: Float = 0 {
        didSet {
            if let s = session, quality != oldValue {
                let q = VTSessionSetProperty(s, key: kVTCompressionPropertyKey_Quality, value: NSNumber(value: quality))
                // Encoders that can't aim for a quality get a generous data rate instead.
                if q != noErr {
                    let rate = max(8_000_000, Int(Float(width * height) * 20 * quality))
                    VTSessionSetProperty(
                        s, key: kVTCompressionPropertyKey_AverageBitRate, value: NSNumber(value: rate))
                }
            }
        }
    }
    deinit { if let s = session { VTCompressionSessionInvalidate(s) } }

    func encode(_ image: CVPixelBuffer, keyframe: Bool) {
        guard let session = session else { return }
        let time = CMTime(seconds: CACurrentMediaTime(), preferredTimescale: 1_000_000)
        let props = keyframe ? [kVTEncodeFrameOptionKey_ForceKeyFrame as String: true] as CFDictionary : nil
        let output = self.output
        VTCompressionSessionEncodeFrame(
            session, imageBuffer: image, presentationTimeStamp: time, duration: .invalid, frameProperties: props,
            infoFlagsOut: nil
        ) { status, _, sample in
            guard status == noErr, let sample = sample, let (data, key) = Encoder.annexB(sample) else { return }
            output(data, key)
        }
    }
    /// VideoToolbox gives length-prefixed units; the PC wants start codes, with the stream header before each
    /// keyframe.
    private static func annexB(_ sample: CMSampleBuffer) -> (Data, Bool)? {
        guard let block = CMSampleBufferGetDataBuffer(sample) else { return nil }
        let startCode = Data([0, 0, 0, 1])
        var key = true
        if let list = CMSampleBufferGetSampleAttachmentsArray(sample, createIfNecessary: false) as? [[String: Any]],
            let first = list.first
        {
            key = !((first[kCMSampleAttachmentKey_NotSync as String] as? Bool) ?? false)
        }
        var out = Data()
        if key, let format = CMSampleBufferGetFormatDescription(sample) {
            var count = 0
            CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
                format, parameterSetIndex: 0, parameterSetPointerOut: nil, parameterSetSizeOut: nil,
                parameterSetCountOut: &count, nalUnitHeaderLengthOut: nil)
            for i in 0..<count {
                var p: UnsafePointer<UInt8>?, n = 0
                if CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
                    format, parameterSetIndex: i, parameterSetPointerOut: &p, parameterSetSizeOut: &n,
                    parameterSetCountOut: nil, nalUnitHeaderLengthOut: nil) == noErr, let p = p
                {
                    out.append(startCode)
                    out.append(p, count: n)
                }
            }
        }
        let total = CMBlockBufferGetDataLength(block)
        var bytes = [UInt8](repeating: 0, count: total)
        guard total > 4, CMBlockBufferCopyDataBytes(block, atOffset: 0, dataLength: total, destination: &bytes) == noErr
        else { return nil }
        var i = 0
        while i + 4 <= total {
            let n = Int(bytes[i]) << 24 | Int(bytes[i + 1]) << 16 | Int(bytes[i + 2]) << 8 | Int(bytes[i + 3])
            if n <= 0 || i + 4 + n > total { break }
            out.append(startCode)
            out.append(contentsOf: bytes[(i + 4)..<(i + 4 + n)])
            i += 4 + n
        }
        return (out, key)
    }
}

/// Whether two pictures are the same, dot for dot. Stops at the first difference. What lies between the rows
/// doesn't count.
func samePicture(_ a: CVPixelBuffer, _ b: CVPixelBuffer) -> Bool {
    if a === b { return true }
    let planes = CVPixelBufferGetPlaneCount(a)
    guard planes == 2, CVPixelBufferGetPlaneCount(b) == planes,
        CVPixelBufferGetPixelFormatType(a) == CVPixelBufferGetPixelFormatType(b),
        CVPixelBufferGetWidth(a) == CVPixelBufferGetWidth(b), CVPixelBufferGetHeight(a) == CVPixelBufferGetHeight(b),
        CVPixelBufferLockBaseAddress(a, .readOnly) == kCVReturnSuccess
    else { return false }
    defer { CVPixelBufferUnlockBaseAddress(a, .readOnly) }
    guard CVPixelBufferLockBaseAddress(b, .readOnly) == kCVReturnSuccess else { return false }
    defer { CVPixelBufferUnlockBaseAddress(b, .readOnly) }
    for p in 0..<planes {
        guard let x = CVPixelBufferGetBaseAddressOfPlane(a, p), let y = CVPixelBufferGetBaseAddressOfPlane(b, p) else {
            return false
        }
        // the second plane has two values per dot
        let across = CVPixelBufferGetWidthOfPlane(a, p) * (p + 1), i = CVPixelBufferGetBytesPerRowOfPlane(a, p),
            j = CVPixelBufferGetBytesPerRowOfPlane(b, p)
        for row in 0..<CVPixelBufferGetHeightOfPlane(a, p) where memcmp(x + row * i, y + row * j, across) != 0 {
            return false
        }
    }
    return true
}

final class WindowStream: NSObject, SCStreamOutput, SCStreamDelegate, @unchecked Sendable {
    let wid: CGWindowID
    private let channel: Channel
    private let queue = DispatchQueue(label: "porthole.stream", qos: .userInteractive)
    private var live: SCStream?, encoder: Encoder?
    private var margins: Margins, handle: SCWindow?
    private var points: CGSize, scale: CGFloat, fps: Int, native: CGFloat = 1, sentSize = CGSize.zero,
        halver = Halver(), lastShown = CGSize.zero
    private var paused = false, stopped = false, starting = false, needKey = true, waitingForRoom = false
    private var applied: Picture?, last: CVPixelBuffer?, captured: CVPixelBuffer? /* as it came, before any halving */,
        lastAt = 0.0, touchUps = 0, failures = 0, checking = false

    init(
        wid: CGWindowID, points: CGSize, margins: Margins, handle: SCWindow?, scale: CGFloat, fps: Int, channel: Channel
    ) {
        self.margins = margins
        self.handle = handle
        self.wid = wid
        self.points = points
        self.scale = scale
        self.fps = fps
        self.channel = channel
        super.init()
        queue.async { self.begin() }
    }
    func configure(scale: CGFloat, fps: Int) {
        queue.async {
            self.scale = scale
            self.fps = fps
            self.needKey = true
            self.resend()
            self.apply()
        }
    }
    func resized(_ p: CGSize, _ m: Margins) {
        queue.async {
            self.points = p
            self.margins = m
            self.apply()
        }
    }
    /// The window moved to a screen with a different pixel density, or the screen's setting changed.
    func density(_ d: CGFloat) {
        queue.async {
            if d >= 1 && d != self.native {
                self.native = d
                self.apply()
            }
        }
    }
    func keyframe() {
        queue.async {
            self.needKey = true
            self.resend()
        }
    }
    func roomAvailable() {
        queue.async {
            if self.waitingForRoom {
                self.waitingForRoom = false
                self.resend()
            }
        }
    }
    func pause(_ p: Bool) {
        queue.async {
            if p == self.paused { return }
            self.paused = p
            self.needKey = true
            if p { self.end() } else { self.begin() }
        }
    }
    func stop() {
        queue.async {
            self.stopped = true
            self.end()
            self.encoder = nil
            self.last = nil
            self.captured = nil
        }
    }

    /// What to capture and show. Resizing by even one pixel would blur everything, so sizes are always exact.
    private func picture() -> Picture {
        var p = Picture(points: points, scale: scale, native: native)
        p.from = CGPoint(x: margins.left, y: margins.top)
        p.cut = margins != .zero
        p.clear = margins.glass
        return p
    }
    private func configuration() -> SCStreamConfiguration {
        WindowStream.configuration(picture(), points: points, native: native, fps: fps)
    }
    static func configuration(_ p: Picture, points: CGSize, native: CGFloat, fps: Int) -> SCStreamConfiguration {
        let c = SCStreamConfiguration()
        c.width = Picture.coded(p.capture.width)
        c.height = Picture.coded(p.capture.height)
        // Otherwise a menu comes out as a shrunken picture of the whole window it belongs to, and the window shows
        // the menu twice.
        if #available(macOS 14.2, *) { c.includeChildWindows = false }
        if p.cut { c.sourceRect = CGRect(origin: p.from, size: points) }
        // otherwise copy the window's pixels one to one
        c.scalesToFit = p.capture.width < (points.width * native).rounded()
        c.minimumFrameInterval = CMTime(value: 1, timescale: CMTimeScale(max(1, min(fps, 120))))
        c.pixelFormat = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange
        c.colorMatrix = kCVImageBufferYCbCrMatrix_ITU_R_709_2
        c.colorSpaceName = CGColorSpace.sRGB
        c.showsCursor = false
        c.capturesAudio = false
        c.queueDepth = 6
        c.ignoreShadowsSingleWindow = true
        c.shouldBeOpaque = !p.clear
        return c
    }
    private func begin() {
        if stopped || paused || starting || live != nil { return }
        starting = true
        let first = handle
        handle = nil
        Task {
            do {
                var target = first
                if target == nil {
                    target = try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: false)
                        .windows.first(where: { $0.windowID == self.wid })
                }
                guard let w = target else { throw PortholeError("window not found") }
                let filter = SCContentFilter(desktopIndependentWindow: w), density = CGFloat(filter.pointPixelScale)
                let (config, size) = self.queue.sync { () -> (SCStreamConfiguration, Picture) in
                    self.native = max(1, density)
                    return (self.configuration(), self.picture())
                }
                let s = SCStream(filter: filter, configuration: config, delegate: self)
                try s.addStreamOutput(self, type: .screen, sampleHandlerQueue: self.queue)
                try await s.startCapture()
                self.queue.async {
                    self.starting = false
                    self.failures = 0
                    if self.stopped || self.paused {
                        Task { try? await s.stopCapture() }
                        return
                    }
                    self.live = s
                    self.applied = size
                    self.apply()
                }
            } catch {
                self.queue.async {
                    self.starting = false
                    self.failures += 1
                    if self.failures < 6 {
                        self.queue.asyncAfter(deadline: .now() + 0.3 * Double(self.failures)) { self.begin() }
                    }
                }
            }
        }
    }
    private func end() {
        if let s = live {
            live = nil
            Task { try? await s.stopCapture() }
        }
    }
    private func apply() {
        let size = picture()
        guard let s = live, size != applied else { return }
        applied = size
        let c = configuration()
        Task { try? await s.updateConfiguration(c) }
    }

    func stream(_ stream: SCStream, didOutputSampleBuffer sample: CMSampleBuffer, of type: SCStreamOutputType) {
        guard type == .screen, !paused, !stopped, let image = CMSampleBufferGetImageBuffer(sample) else { return }
        if let info =
            (CMSampleBufferGetSampleAttachmentsArray(sample, createIfNecessary: false) as? [[SCStreamFrameInfo: Any]])?
            .first,
            // nothing changed on screen
            let raw = info[.status] as? Int, raw != SCFrameStatus.complete.rawValue
        {
            return
        }
        // While resizing, a frame of the old size can still arrive; then its own size is the best answer.
        let want = picture(), w = CVPixelBufferGetWidth(image), h = CVPixelBufferGetHeight(image),
            current = Picture.coded(want.capture.width) == w && Picture.coded(want.capture.height) == h
        // While one window is busy, macOS sends all the others again too, 55 times a second (measured), though
        // nothing in them changed.
        if !needKey, current, want.shown == lastShown, let before = captured, samePicture(before, image) { return }
        let picture = want.half ? halver.half(image) : image
        captured = image
        guard let image = picture else {
            captured = nil
            return
        }
        lastShown =
            current ? want.shown : CGSize(width: CVPixelBufferGetWidth(image), height: CVPixelBufferGetHeight(image))
        last = image
        lastAt = CACurrentMediaTime()
        touchUps = 3
        checkSoon(0.09)
        // ease off when the network is falling behind
        send(image, quality: channel.backlog > 250_000 ? 0.6 : 0.85)
    }
    func stream(_ stream: SCStream, didStopWithError error: Error) {
        queue.async {
            if self.live === stream { self.live = nil }
            self.queue.asyncAfter(deadline: .now() + 0.3) { self.begin() }
        }
    }
    private func resend() { if let i = last, !paused { send(i, quality: 0.85) } }
    private func send(_ image: CVPixelBuffer, quality: Float) {
        // If the network is behind, skip frames and send the newest one when there is room, instead of falling
        // further behind.
        if channel.backlog > 600_000 {
            waitingForRoom = true
            return
        }
        let w = CVPixelBufferGetWidth(image), h = CVPixelBufferGetHeight(image)
        let shown = lastShown
        if shown != sentSize {
            sentSize = shown
            encoder = nil
        }
        if encoder == nil || encoder!.width != w || encoder!.height != h {
            let channel = self.channel, wid = self.wid
            encoder = try? Encoder(width: w, height: h, fps: fps) { data, key in
                channel.send(
                    Msg.video,
                    Writer().u32(wid).flag(key).u16(UInt16(shown.width)).u16(UInt16(shown.height)).u64(
                        UInt64(CACurrentMediaTime() * 1_000_000)
                    ).raw(data).data)
            }
            needKey = true
        }
        encoder?.quality = quality
        encoder?.encode(image, keyframe: needKey)
        if encoder != nil { needKey = false }
    }
    /// When a window goes still, macOS stops sending frames. Encode the last one a few more times so text settles
    /// to full sharpness.
    private func idle() {
        guard touchUps > 0, !paused, !stopped, let i = last else { return }
        if CACurrentMediaTime() - lastAt > 0.08 {
            touchUps -= 1
            send(i, quality: 0.92)
        }
        if touchUps > 0 { checkSoon(0.05) }
    }
    /// Only runs after a change, so a still window costs nothing at all.
    private func checkSoon(_ delay: Double) {
        if checking { return }
        checking = true
        queue.asyncAfter(deadline: .now() + delay) { [weak self] in
            self?.checking = false
            self?.idle()
        }
    }
}
