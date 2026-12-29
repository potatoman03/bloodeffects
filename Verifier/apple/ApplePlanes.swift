// Independent, sequential Apple decoder cross-check. Read one pair at a time.
// swiftc -O -parse-as-library ApplePlanes.swift -o apple-planes
// ./apple-planes REFERENCE.mp4 CANDIDATE.mp4 >pictures.json
import AVFoundation
import Foundation

struct CheckError: Error, CustomStringConvertible {
    let description: String
    init(_ s: String) {description=s}
}

final class Source {
    let asset: AVURLAsset
    let reader: AVAssetReader
    let output: AVAssetReaderTrackOutput
    let duration: CMTime
    init(_ path:String) async throws {
        let file=AVURLAsset(url:URL(fileURLWithPath:path), options:[AVURLAssetPreferPreciseDurationAndTimingKey:true])
        let tracks=try await file.loadTracks(withMediaType:.video)
        guard tracks.count==1 else {throw CheckError("Expected one video track.")}
        let track=tracks[0]
        let span=try await track.load(.timeRange)
        guard span.start == .zero, span.duration.isNumeric, span.duration > .zero,
              try await track.load(.preferredTransform).isIdentity else {
            throw CheckError("Expected an unrotated video starting at zero.")
        }
        let stream=try AVAssetReader(asset:file)
        let decoded=AVAssetReaderTrackOutput(track:track,outputSettings:[
            kCVPixelBufferPixelFormatTypeKey as String:Int(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)])
        decoded.alwaysCopiesSampleData=false
        guard stream.canAdd(decoded) else {throw CheckError("Apple decoder is unavailable.")}
        stream.add(decoded)
        guard stream.startReading() else {throw stream.error ?? CheckError("Decode failed.")}
        asset=file
        duration=span.duration
        reader=stream
        output=decoded
    }
    func next() throws -> CMSampleBuffer? {
        if let sample=output.copyNextSampleBuffer() {return sample}
        guard reader.status == .completed else {throw reader.error ?? CheckError("Incomplete stream.")}
        return nil
    }
    deinit { reader.cancelReading() }
}

@main struct ApplePlanes {
    static func main() async {
        do { try await compare() }
        catch { FileHandle.standardError.write(Data("\(error)\n".utf8));exit(1) }
    }
    static func compare() async throws {
        guard CommandLine.arguments.count==3 else {throw CheckError("Supply two MP4 filenames.")}
        let a=try await Source(CommandLine.arguments[1])
        let b=try await Source(CommandLine.arguments[2])
        guard a.duration==b.duration else {throw CheckError("Unequal video durations.")}
        var last=CMTime.invalid, step=CMTime.invalid, index=0, count=0, peak=0, changed=0, first = -1, worst = -1
        var total:Int64=0, samples:Int64=0, peakSamples:Int64=0
        var width=0,height=0
        while try autoreleasepool(invoking: { () throws -> Bool in
            let sa=try a.next(), sb=try b.next()
            guard let sa, let sb else {
                guard sa==nil && sb==nil else {throw CheckError("Different frame counts.")}
                return false
            }
            // AVFoundation may omit a duration on decoded buffers. Check
            // exact presentation timestamps and infer the constant step
            // from adjacent frames. Both tracks must end on that grid.
            let pts=CMSampleBufferGetPresentationTimeStamp(sa)
            guard pts.isNumeric, CMSampleBufferGetPresentationTimeStamp(sb)==pts,
                  index==0 ? pts == .zero : pts > last else {throw CheckError("Timestamp mismatch at frame \(index).")}
            if index>0 {
                let distance=CMTimeSubtract(pts,last)
                if !step.isValid {step=distance}
                guard distance==step else {throw CheckError("Variable frame time at \(index).")}
            }
            for entry in [sa,sb] {
                let d=CMSampleBufferGetDuration(entry)
                if d.isNumeric {
                    if !step.isValid {step=d}
                    guard d > .zero && d==step else {throw CheckError("Duration mismatch at \(index).")}
                }
            }
            last=pts
            guard let x=CMSampleBufferGetImageBuffer(sa), let y=CMSampleBufferGetImageBuffer(sb) else {
                throw CheckError("Missing decoded video surface.")
            }
            if index==0 {width=CVPixelBufferGetWidth(x);height=CVPixelBufferGetHeight(x)}
            for image in [x,y] {
                guard CVPixelBufferGetWidth(image)==width, CVPixelBufferGetHeight(image)==height,
                      CVPixelBufferGetPixelFormatType(image)==kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                      width%2==0 && height%2==0 && CVPixelBufferGetPlaneCount(image)==2 else {
                    throw CheckError("Unexpected dimensions or plane layout.")
                }
            }
            guard CVPixelBufferLockBaseAddress(x,.readOnly)==kCVReturnSuccess else {throw CheckError("Cannot read reference pixels.")}
            defer {CVPixelBufferUnlockBaseAddress(x,.readOnly)}
            guard CVPixelBufferLockBaseAddress(y,.readOnly)==kCVReturnSuccess else {throw CheckError("Cannot read candidate pixels.")}
            defer {CVPixelBufferUnlockBaseAddress(y,.readOnly)}
            var local:Int64=0
            for p in 0..<2 {
                let rows=p==0 ? height : height/2
                let sx=CVPixelBufferGetBytesPerRowOfPlane(x,p),sy=CVPixelBufferGetBytesPerRowOfPlane(y,p)
                guard sx>=width && sy>=width,
                      CVPixelBufferGetHeightOfPlane(x,p)==rows && CVPixelBufferGetHeightOfPlane(y,p)==rows,
                      let xx=CVPixelBufferGetBaseAddressOfPlane(x,p), let yy=CVPixelBufferGetBaseAddressOfPlane(y,p) else {
                    throw CheckError("Incomplete picture plane.")
                }
                samples += Int64(rows*width)
                if sx==width && sy==width && memcmp(xx,yy,rows*width)==0 {continue}
                #if BLOOD_PLANES_SIMD
                let delta = blood_plane_delta(xx.assumingMemoryBound(to: UInt8.self), sx,
                                              yy.assumingMemoryBound(to: UInt8.self), sy, width, rows)
                local += delta.squared
                changed += Int(delta.changed)
                peak = max(peak, Int(delta.maximum))
                #else
                for j in 0..<rows {
                    let r=xx.advanced(by:j*sx).assumingMemoryBound(to:UInt8.self)
                    let s=yy.advanced(by:j*sy).assumingMemoryBound(to:UInt8.self)
                    if memcmp(r,s,width)==0 {continue}
                    for k in 0..<width where r[k] != s[k] {
                        let v=abs(Int(r[k])-Int(s[k]))
                        local+=Int64(v*v)
                        changed+=1
                        peak=max(v,peak)
                    }
                }
                #endif
            }
            if local==0 {count+=1}
            else {
                if first<0 {first=index}
                if local>peakSamples {worst=index;peakSamples=local}
                total+=local
            }
            index+=1
            if index%600==0 {FileHandle.standardError.write(Data("Frames \(index)\n".utf8))}
            return true
        }) {}
        if index==1 && !step.isValid {step=a.duration}
        let pts=CMTimeAdd(last,step)
        guard index>0 && pts==a.duration else {throw CheckError("Incomplete presentation.")}
        let report:[String:Any]=["method":"AVAssetReader NV12 8-bit video range","frames":index,"exactFrames":count,
            "firstChange":first,"largestErrorFrame":worst,"changed":changed,"squaredError":total,
            "maxDifference":peak,"samples":samples,"width":width,"height":height,"duration":pts.seconds,
            "matchingPresentationTimes":true]
        print(String(decoding:try JSONSerialization.data(withJSONObject:report,options:[.prettyPrinted,.sortedKeys]),as:UTF8.self))
        if count != index {exit(3)}
    }
}
