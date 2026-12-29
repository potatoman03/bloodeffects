// Verify Apple's own movie reader on the 4K/30 numbered five-shot fixture.
// swiftc -O -parse-as-library HostReadback.swift -o host-reader
// Count video packets in presentation order even on a B-frame timeline.
// Publish the measured AAC priming and endpoint, including discrepancies.
import Foundation
import AVFoundation
import CoreVideo
import CryptoKit

struct TestError: Error, CustomStringConvertible {
    let description: String
    init(_ value: String) { description=value }
}

@main struct Readback {
    static func main() async {
        do { try await inspect() }
        catch { FileHandle.standardError.write(Data(String(describing:error).utf8)); exit(1) }
    }
    static func inspect() async throws {
        let allMirror = CommandLine.arguments.count == 3 && CommandLine.arguments.last == "--all-mirror"
        let editedProject = CommandLine.arguments.count == 3 && CommandLine.arguments.last == "--edited-project"
        let revision = editedProject || (CommandLine.arguments.count == 3 && CommandLine.arguments.last == "--revision")
        guard CommandLine.arguments.count == 2 || revision || allMirror else { throw TestError("Pass the final five-shot MP4.") }
        let url = URL(fileURLWithPath: CommandLine.arguments[1])
        let movie = AVURLAsset(url:url,options:[AVURLAssetPreferPreciseDurationAndTimingKey:true])
        let (playable, duration) = try await movie.load(.isPlayable,.duration)
        guard playable, abs(duration.seconds-600)<0.001 else { throw TestError("Not playable or unexpected duration") }
        var stats:[String:Any] = ["file":url.lastPathComponent,"playable":playable,"duration":duration.seconds]
        for type:AVMediaType in [.video,.audio] {
            guard let track = try await movie.loadTracks(withMediaType:type).first else { throw TestError("Missing track") }
            let r = try AVAssetReader(asset:movie)
            let output = AVAssetReaderTrackOutput(track:track,outputSettings:nil)
            output.alwaysCopiesSampleData = false
            r.add(output)
            guard r.startReading() else { throw r.error ?? TestError("Start reading") }
            let mappings=try await track.load(.segments)
            let edits=mappings.map{ s in
                ["mediaStart":s.timeMapping.source.start.seconds,"mediaDuration":s.timeMapping.source.duration.seconds,
                 "presentationStart":s.timeMapping.target.start.seconds,"presentationDuration":s.timeMapping.target.duration.seconds]
                    .mapValues{ v in v.isFinite ? v : -1 }
            }
            var samples=0, end=0.0, minOffset=0.0, maxGap=0.0
            var times:[(Double,Double)]=[]
            while true {
                let more:Bool = autoreleasepool {
                    guard let x=output.copyNextSampleBuffer() else {return false}
                    let pts=CMSampleBufferGetPresentationTimeStamp(x).seconds
                    let dur=CMSampleBufferGetDuration(x).seconds
                    let n=CMSampleBufferGetNumSamples(x)
                    if n>0 {
                        guard pts.isFinite, dur.isFinite, dur>0 else {return false}
                        times.append((pts,dur))
                        samples+=n
                    }
                    return true
                }
                if !more { break }
            }
            guard r.status == .completed else { throw r.error ?? TestError("Incomplete compressed stream") }
            guard !times.isEmpty else {throw TestError("No presentation timestamps")}
            let reordered=zip(times,times.dropFirst()).filter{$0.0.0>$0.1.0}.count
            times.sort{$0.0<$1.0}
            minOffset=times[0].0
            end=minOffset
            // Some H.264 tracks with B-pictures use an MP4 edit to map
            // positive presentation timestamps to time zero in the movie.
            // Retain the original times and require an exact mapping for any shift.
            var shift=0.0
            if type == .video && abs(minOffset)>0.0001 {
                guard mappings.count==1,let mapping=mappings.first?.timeMapping,
                      abs(mapping.source.start.seconds-minOffset)<0.0001,
                      abs(mapping.target.start.seconds)<0.0001,
                      abs(mapping.source.duration.seconds-600)<0.0001,
                      abs(mapping.target.duration.seconds-600)<0.0001 else {
                    throw TestError("Video has an unexplained PTS shift \(minOffset). Edits \(edits)")
                }
                shift=mapping.source.start.seconds-mapping.target.start.seconds
            }
            var gridError=0.0
            for (i,t) in times.enumerated() {
                maxGap=max(maxGap,abs(t.0-end))
                if type == .video {gridError=max(gridError,abs(t.0-shift-Double(i)/30))}
                end=t.0+t.1
            }
            if type == .video {
                guard samples==18_000, times.count==18_000, abs(end-shift-600)<0.0001, gridError<0.0001, maxGap<0.0001 else {
                    throw TestError("Invalid video timing \(samples), \(minOffset) to \(end), gap \(maxGap), error \(gridError)")
                }
            }
            stats[type.rawValue]=["compressedSamples":samples,"firstPTS":minOffset,"end":end,"maxGap":maxGap,
                "outOfPresentationOrder":reordered,"videoGridError":gridError,"edits":edits,
                 "videoTimeShift":shift,"presentationEnd":end-shift] as [String:Any]
        }
        let audio = try await movie.loadTracks(withMediaType:.audio)[0]
        let reader=try AVAssetReader(asset:movie)
        let pcm=AVAssetReaderTrackOutput(track:audio,outputSettings:[
            AVFormatIDKey:kAudioFormatLinearPCM,AVLinearPCMIsFloatKey:true,
            AVLinearPCMIsNonInterleaved:false,AVLinearPCMBitDepthKey:32,
            AVNumberOfChannelsKey:2, AVSampleRateKey:48000.0])
        reader.add(pcm)
        guard reader.startReading() else { throw reader.error ?? TestError("PCM unavailable") }
        var offsets=[Int](repeating:-1,count:1200)
        var total=0
        var digest=SHA256()
        while try autoreleasepool(invoking:{ () throws -> Bool in
            guard let chunk=pcm.copyNextSampleBuffer() else {return false}
            let n=CMSampleBufferGetNumSamples(chunk)
            guard let block=CMSampleBufferGetDataBuffer(chunk), n>0, total+n<=28_896_000 else {
                throw TestError("Unexpected PCM buffer")
            }
            var values=[Float](repeating:0,count:n*2)
            guard values.withUnsafeMutableBytes({ CMBlockBufferCopyDataBytes(block,atOffset:0,
                dataLength:$0.count,destination:$0.baseAddress!) }) == 0 else {throw TestError("PCM read failed")}
            values.withUnsafeBytes { digest.update(bufferPointer:$0) }
            for k in 0..<n where total+k<28_800_000 {
                let pos=total+k
                for c in 0..<2 {
                    let index=(pos/48000)*2+c
                    if offsets[index]<0 && abs(values[k*2+c])>0.018 { offsets[index]=pos%48000 }
                }
            }
            total+=n
            return true
        }) {}
        guard reader.status == .completed, total>=28_704_000 else {throw TestError("PCM did not match")}
        let error=(0..<2).map { c in stride(from:c,to:1200,by:2).map{abs(offsets[$0]-c*24000)}.max()! }
        let exactLength=total==28_800_000
        stats["decodedAudio"]=["float32SHA256":digest.finalize().map{String(format:"%02x",$0)}.joined(),
            "samplesPerChannel":total,"onsets":offsets.filter{$0>=0}.count,
            "maxErrorSamples":error, "exactLength":exactLength,
            "withinOneMillisecond":(!offsets.contains(-1) && error.max()!<=48)] as [String:Any]
        let track = try await movie.loadTracks(withMediaType:.video)[0]
        var decoded:[[String:Int]]=[]
        var positions = revision ? [17999,0,3598,3599,3600,3601,3659,3660,3718,3719,3720,3721,7199,7200,7201,10799,10800,10801,14399,14400,14401,6123,298,1] : [17999,0,3598,3599,3600,3601,7199,7200,7201,10799,10800,10801,14399,14400,14401,7451,2019,11947,16547,6123,298,1]
        if editedProject { positions += [3589,3590,3591,3592,3647,3648,3704,3705,3760,3761,3762,3763] }
        for at in positions {
            let mirrored = allMirror || (revision && (3600..<3720).contains(at))
            let got:Int = try autoreleasepool {
                let reader=try AVAssetReader(asset:movie)
                let output=AVAssetReaderTrackOutput(track:track,outputSettings:[
                    kCVPixelBufferPixelFormatTypeKey as String: Int(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)])
                output.alwaysCopiesSampleData=false
                reader.add(output)
                let time = CMTime(value:CMTimeValue(at),timescale:30)
                reader.timeRange = CMTimeRange(start:time,duration:CMTime(value:1,timescale:30))
                guard reader.startReading(), let s=output.copyNextSampleBuffer(),
                      let buf=CMSampleBufferGetImageBuffer(s), CMTimeCompare(CMSampleBufferGetPresentationTimeStamp(s),time)==0
                    else { throw reader.error ?? TestError("Could not seek to \(at)") }
                defer { reader.cancelReading() }
                CVPixelBufferLockBaseAddress(buf,.readOnly)
                defer { CVPixelBufferUnlockBaseAddress(buf,.readOnly) }
                guard CVPixelBufferGetWidth(buf)==3840 && CVPixelBufferGetHeight(buf)==2160,
                      let y=CVPixelBufferGetBaseAddressOfPlane(buf,0) else {throw TestError("Unexpected dimensions")}
                let row = y.assumingMemoryBound(to:UInt8.self).advanced(by:48 * CVPixelBufferGetBytesPerRowOfPlane(buf,0))
                var id=0
                for i in 0..<16 {
                    let x=96*i+48
                    if row[mirrored ? 3839-x : x]>125 {id |= 1<<i}
                }
                return id
            }
            let want=revision && !editedProject ? at : [1,0,3,2,4][at/3600]*3600 + at%3600
            guard got==want else {throw TestError("Seek to \(at) gave ID \(got), expected \(want)")}
            decoded.append(["output":at,"source":got])
        }
        if allMirror {stats["mirroredSeeks"]=positions}
        if revision {stats["mirroredSeeks"]=positions.filter{(3600..<3720).contains($0)}}
        stats["decodedSeeks"]=decoded
        let data=try JSONSerialization.data(withJSONObject:stats,options:[.prettyPrinted,.sortedKeys])
        print(String(decoding:data,as:UTF8.self))
    }
}
