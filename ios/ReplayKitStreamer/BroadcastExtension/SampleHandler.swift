import Darwin
import Foundation
import os
import ReplayKit
import VideoToolbox

// Low-latency, 60-FPS ReplayKit USB H.264 streamer (TCP port 8200).
// Minimizes allocations and dispatch hops to keep RAM well under 50 MB and latency minimal.
final class SampleHandler: RPBroadcastSampleHandler {
    private let acceptQueue = DispatchQueue(label: "com.pcm.ios.accept", qos: .userInitiated)
    private let sendQueue = DispatchQueue(label: "com.pcm.ios.send", qos: .userInteractive)

    private var fdLock = os_unfair_lock_s()
    private var encodeStateLock = os_unfair_lock_s()
    private var bufferLock = os_unfair_lock_s()
    private var sendLock = os_unfair_lock_s()
    private var pendingSendBytes: Int = 0
    private var listenFd: Int32 = -1
    private var clientFd: Int32 = -1
    private var acceptSource: DispatchSourceRead?

    private var compressionSession: VTCompressionSession?
    private var encodedWidth: Int32 = 0
    private var encodedHeight: Int32 = 0
    private var forceKeyframeNext: Bool = true
    private var reusableBuffer = Data(capacity: 512 * 1024)

    // 720p short edge (720x1556 on iPhone XS) cuts encode/USB payload ~35% for lowest mirror latency.
    private let maxShortEdge: Int32 = 720

    override func broadcastStarted(withSetupInfo setupInfo: [String: NSObject]?) {
        startListening(port: 8200)
    }

    override func broadcastFinished() {
        os_unfair_lock_lock(&encodeStateLock)
        teardownEncoder()
        os_unfair_lock_unlock(&encodeStateLock)
        stopListening()
    }

    override func processSampleBuffer(_ sampleBuffer: CMSampleBuffer, with sampleBufferType: RPSampleBufferType) {
        guard sampleBufferType == .video else { return }
        guard let imageBuffer = CMSampleBufferGetImageBuffer(sampleBuffer) else { return }

        os_unfair_lock_lock(&fdLock)
        let hasClient = (clientFd >= 0)
        os_unfair_lock_unlock(&fdLock)
        guard hasClient else { return }

        // Backpressure BEFORE encoding so IOSurface is never torn and stale USB queues never build up.
        os_unfair_lock_lock(&sendLock)
        let backlog = pendingSendBytes
        os_unfair_lock_unlock(&sendLock)
        if backlog > 220_000 {
            os_unfair_lock_lock(&encodeStateLock)
            forceKeyframeNext = true
            os_unfair_lock_unlock(&encodeStateLock)
            return
        }

        let srcW = Int32(CVPixelBufferGetWidth(imageBuffer))
        let srcH = Int32(CVPixelBufferGetHeight(imageBuffer))
        guard srcW > 0, srcH > 0 else { return }

        let orientFlags = extractOrientationFlags(from: sampleBuffer)
        let (targetW, targetH) = computeTargetDimensions(srcW: srcW, srcH: srcH)
        let pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer)
        let duration = CMSampleBufferGetDuration(sampleBuffer)
        let frameDuration = duration.isValid ? duration : CMTime(value: 1, timescale: 60)

        // Encode SYNCHRONOUSLY while ReplayKit holds the IOSurface valid; avoids async surface tearing.
        os_unfair_lock_lock(&encodeStateLock)
        ensureEncoder(width: targetW, height: targetH)
        guard let session = compressionSession else {
            os_unfair_lock_unlock(&encodeStateLock)
            return
        }
        let needKeyframe = forceKeyframeNext
        forceKeyframeNext = false
        let frameProps: CFDictionary? = needKeyframe
            ? [kVTEncodeFrameOptionKey_ForceKeyFrame: true] as CFDictionary
            : nil
        let refOri = UnsafeMutableRawPointer(bitPattern: Int(orientFlags) + 1)

        VTCompressionSessionEncodeFrame(
            session,
            imageBuffer: imageBuffer,
            presentationTimeStamp: pts,
            duration: frameDuration,
            frameProperties: frameProps,
            sourceFrameRefcon: refOri,
            infoFlagsOut: nil
        )
        os_unfair_lock_unlock(&encodeStateLock)
    }

    private func computeTargetDimensions(srcW: Int32, srcH: Int32) -> (Int32, Int32) {
        let shortEdge = min(srcW, srcH)
        let scale: Double = shortEdge > maxShortEdge ? Double(maxShortEdge) / Double(shortEdge) : 1.0
        var w = Int32((Double(srcW) * scale).rounded()) & ~1
        var h = Int32((Double(srcH) * scale).rounded()) & ~1
        w = max(w, 2)
        h = max(h, 2)
        return (w, h)
    }

    private func extractOrientationFlags(from sampleBuffer: CMSampleBuffer) -> UInt32 {
        guard let rawOrient = CMGetAttachment(
            sampleBuffer,
            key: RPVideoSampleOrientationKey as CFString,
            attachmentModeOut: nil
        ) as? NSNumber else {
            return 0
        }
        switch CGImagePropertyOrientation(rawValue: rawOrient.uint32Value) {
        case .right: return 1 << 2
        case .down: return 2 << 2
        case .left: return 3 << 2
        default: return 0
        }
    }

    private func ensureEncoder(width: Int32, height: Int32) {
        if compressionSession != nil && encodedWidth == width && encodedHeight == height {
            return
        }
        teardownEncoder()

        var session: VTCompressionSession?
        let selfPtr = Unmanaged.passUnretained(self).toOpaque()
        let outputCb: VTCompressionOutputCallback = { refcon, sourceFrameRefcon, status, _, sampleBuffer in
            guard status == noErr, let refcon = refcon, let sb = sampleBuffer else { return }
            let orientFlags = sourceFrameRefcon.map { UInt32(max(0, Int(bitPattern: $0) - 1)) } ?? 0
            let handler = Unmanaged<SampleHandler>.fromOpaque(refcon).takeUnretainedValue()
            handler.handleEncodedSample(sb, orientFlags: orientFlags)
        }

        var usedLowLatencySpec = false
        var status: OSStatus = -1
        if #available(iOS 14.5, *) {
            let encoderSpec: [String: Any] = [
                kVTVideoEncoderSpecification_EnableLowLatencyRateControl as String: true
            ]
            status = VTCompressionSessionCreate(
                allocator: kCFAllocatorDefault,
                width: width,
                height: height,
                codecType: kCMVideoCodecType_H264,
                encoderSpecification: encoderSpec as CFDictionary,
                imageBufferAttributes: nil,
                compressedDataAllocator: nil,
                outputCallback: outputCb,
                refcon: selfPtr,
                compressionSessionOut: &session
            )
            if status == noErr && session != nil {
                usedLowLatencySpec = true
            } else {
                session = nil
            }
        }
        if session == nil {
            status = VTCompressionSessionCreate(
                allocator: kCFAllocatorDefault,
                width: width,
                height: height,
                codecType: kCMVideoCodecType_H264,
                encoderSpecification: nil,
                imageBufferAttributes: nil,
                compressedDataAllocator: nil,
                outputCallback: outputCb,
                refcon: selfPtr,
                compressionSessionOut: &session
            )
        }

        guard status == noErr, let session = session else { return }

        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_RealTime, value: kCFBooleanTrue)
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_AllowFrameReordering, value: kCFBooleanFalse)
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_MaxFrameDelayCount, value: 0 as CFNumber)
        VTSessionSetProperty(
            session,
            key: kVTCompressionPropertyKey_ProfileLevel,
            value: usedLowLatencySpec ? kVTProfileLevel_H264_High_AutoLevel : kVTProfileLevel_H264_Baseline_AutoLevel
        )
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_ExpectedFrameRate, value: 60 as CFNumber)
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_MaxKeyFrameInterval, value: 60 as CFNumber)
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration, value: 1.0 as CFNumber)
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_AverageBitRate, value: 12_000_000 as CFNumber)
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_Quality, value: 0.85 as CFNumber)
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_ColorPrimaries, value: kCVImageBufferColorPrimaries_ITU_R_709_2)
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_TransferFunction, value: kCVImageBufferTransferFunction_ITU_R_709_2)
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_YCbCrMatrix, value: kCVImageBufferYCbCrMatrix_ITU_R_709_2)
        VTCompressionSessionPrepareToEncodeFrames(session)

        compressionSession = session
        encodedWidth = width
        encodedHeight = height
    }

    private func teardownEncoder() {
        if let session = compressionSession {
            VTCompressionSessionInvalidate(session)
            compressionSession = nil
        }
        encodedWidth = 0
        encodedHeight = 0
    }

    private func handleEncodedSample(_ sampleBuffer: CMSampleBuffer, orientFlags: UInt32) {
        os_unfair_lock_lock(&fdLock)
        let activeFd = clientFd
        os_unfair_lock_unlock(&fdLock)
        guard activeFd >= 0 else { return }

        guard let fmt = CMSampleBufferGetFormatDescription(sampleBuffer) else { return }
        let dims = CMVideoFormatDescriptionGetDimensions(fmt)
        guard dims.width > 0, dims.height > 0 else { return }

        var isKeyframe = false
        if let attachments = CMSampleBufferGetSampleAttachmentsArray(sampleBuffer, createIfNecessary: false) as? [[CFString: Any]],
           let first = attachments.first {
            let notSync = (first[kCMSampleAttachmentKey_NotSync] as? Bool) ?? false
            isKeyframe = !notSync
        }

        os_unfair_lock_lock(&bufferLock)
        reusableBuffer.removeAll(keepingCapacity: true)
        reusableBuffer.append(contentsOf: repeatElement(UInt8(0), count: 16))
        let startCode: [UInt8] = [0x00, 0x00, 0x00, 0x01]

        if isKeyframe {
            var spsPtr: UnsafePointer<UInt8>?
            var spsLen: Int = 0
            var ppsPtr: UnsafePointer<UInt8>?
            var ppsLen: Int = 0
            if CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt, parameterSetIndex: 0, parameterSetPointerOut: &spsPtr, parameterSetSizeOut: &spsLen, parameterSetCountOut: nil, nalUnitHeaderLengthOut: nil) == noErr,
               let spsPtr = spsPtr {
                reusableBuffer.append(contentsOf: startCode)
                reusableBuffer.append(spsPtr, count: spsLen)
            }
            if CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt, parameterSetIndex: 1, parameterSetPointerOut: &ppsPtr, parameterSetSizeOut: &ppsLen, parameterSetCountOut: nil, nalUnitHeaderLengthOut: nil) == noErr,
               let ppsPtr = ppsPtr {
                reusableBuffer.append(contentsOf: startCode)
                reusableBuffer.append(ppsPtr, count: ppsLen)
            }
        }

        guard let block = CMSampleBufferGetDataBuffer(sampleBuffer) else {
            os_unfair_lock_unlock(&bufferLock)
            return
        }
        var totalLen: Int = 0
        var dataPtr: UnsafeMutablePointer<Int8>?
        guard CMBlockBufferGetDataPointer(block, atOffset: 0, lengthAtOffsetOut: nil, totalLengthOut: &totalLen, dataPointerOut: &dataPtr) == noErr,
              let dataPtr = dataPtr else {
            os_unfair_lock_unlock(&bufferLock)
            return
        }

        var offset = 0
        while offset + 4 <= totalLen {
            var naluLenBE: UInt32 = 0
            memcpy(&naluLenBE, dataPtr.advanced(by: offset), 4)
            let naluLen = Int(UInt32(bigEndian: naluLenBE))
            offset += 4
            guard naluLen > 0, offset + naluLen <= totalLen else { break }

            reusableBuffer.append(contentsOf: startCode)
            dataPtr.advanced(by: offset).withMemoryRebound(to: UInt8.self, capacity: naluLen) { ptr in
                reusableBuffer.append(ptr, count: naluLen)
            }
            offset += naluLen
        }

        let payloadLen = reusableBuffer.count - 16
        guard payloadLen > 0 else {
            os_unfair_lock_unlock(&bufferLock)
            return
        }

        var magic = UInt32(0x564D4350).littleEndian // 'PCMV'
        var wLE = UInt16(dims.width).littleEndian
        var hLE = UInt16(dims.height).littleEndian
        var flagsLE = ((isKeyframe ? UInt32(0x3) : UInt32(0x0)) | orientFlags).littleEndian
        var sizeLE = UInt32(payloadLen).littleEndian

        reusableBuffer.withUnsafeMutableBytes { raw in
            guard let base = raw.baseAddress else { return }
            memcpy(base, &magic, 4)
            memcpy(base.advanced(by: 4), &wLE, 2)
            memcpy(base.advanced(by: 6), &hLE, 2)
            memcpy(base.advanced(by: 8), &flagsLE, 4)
            memcpy(base.advanced(by: 12), &sizeLE, 4)
        }

        let packet = Data(reusableBuffer)
        os_unfair_lock_unlock(&bufferLock)

        os_unfair_lock_lock(&sendLock)
        pendingSendBytes += packet.count
        os_unfair_lock_unlock(&sendLock)

        sendQueue.async { [weak self] in
            guard let self = self else { return }
            defer {
                os_unfair_lock_lock(&self.sendLock)
                self.pendingSendBytes = max(0, self.pendingSendBytes - packet.count)
                os_unfair_lock_unlock(&self.sendLock)
            }
            os_unfair_lock_lock(&self.fdLock)
            let curFd = self.clientFd
            os_unfair_lock_unlock(&self.fdLock)
            guard curFd == activeFd else { return }

            let ok = self.writeAll(fd: activeFd, data: packet)
            if !ok {
                os_unfair_lock_lock(&self.fdLock)
                if self.clientFd == activeFd {
                    Darwin.close(self.clientFd)
                    self.clientFd = -1
                }
                os_unfair_lock_unlock(&self.fdLock)
            }
        }
    }

    private func startListening(port: UInt16) {
        acceptQueue.async { [weak self] in
            guard let self = self else { return }
            let fd = Darwin.socket(AF_INET, SOCK_STREAM, 0)
            guard fd >= 0 else { return }

            var yes: Int32 = 1
            setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, socklen_t(MemoryLayout<Int32>.size))
            setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, socklen_t(MemoryLayout<Int32>.size))

            var addr = sockaddr_in()
            addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
            addr.sin_family = sa_family_t(AF_INET)
            addr.sin_port = port.bigEndian
            addr.sin_addr = in_addr(s_addr: INADDR_ANY)

            let bindRes = withUnsafePointer(to: &addr) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                    Darwin.bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
                }
            }
            guard bindRes == 0, Darwin.listen(fd, 2) == 0 else {
                Darwin.close(fd)
                return
            }

            os_unfair_lock_lock(&self.fdLock)
            self.listenFd = fd
            os_unfair_lock_unlock(&self.fdLock)

            let src = DispatchSource.makeReadSource(fileDescriptor: fd, queue: self.acceptQueue)
            src.setEventHandler { [weak self] in
                guard let self = self else { return }
                var clientAddr = sockaddr_in()
                var len = socklen_t(MemoryLayout<sockaddr_in>.size)
                let cfd = withUnsafeMutablePointer(to: &clientAddr) {
                    $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                        Darwin.accept(fd, $0, &len)
                    }
                }
                if cfd >= 0 {
                    var noDelay: Int32 = 1
                    setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &noDelay, socklen_t(MemoryLayout<Int32>.size))
                    setsockopt(cfd, SOL_SOCKET, SO_NOSIGPIPE, &noDelay, socklen_t(MemoryLayout<Int32>.size))
                    var sndBuf: Int32 = 96 * 1024
                    setsockopt(cfd, SOL_SOCKET, SO_SNDBUF, &sndBuf, socklen_t(MemoryLayout<Int32>.size))
                    os_unfair_lock_lock(&self.fdLock)
                    if self.clientFd >= 0 {
                        Darwin.close(self.clientFd)
                    }
                    self.clientFd = cfd
                    os_unfair_lock_unlock(&self.fdLock)

                    os_unfair_lock_lock(&self.encodeStateLock)
                    self.forceKeyframeNext = true
                    os_unfair_lock_unlock(&self.encodeStateLock)
                }
            }
            src.resume()
            self.acceptSource = src
        }
    }

    private func stopListening() {
        acceptQueue.sync {
            acceptSource?.cancel()
            acceptSource = nil
            os_unfair_lock_lock(&fdLock)
            if clientFd >= 0 {
                Darwin.close(clientFd)
                clientFd = -1
            }
            if listenFd >= 0 {
                Darwin.close(listenFd)
                listenFd = -1
            }
            os_unfair_lock_unlock(&fdLock)
        }
    }

    private func writeAll(fd: Int32, data: Data) -> Bool {
        return data.withUnsafeBytes { rawBuf in
            guard let base = rawBuf.baseAddress else { return true }
            var sent = 0
            while sent < data.count {
                let n = Darwin.send(fd, base.advanced(by: sent), data.count - sent, 0)
                if n <= 0 { return false }
                sent += n
            }
            return true
        }
    }
}
