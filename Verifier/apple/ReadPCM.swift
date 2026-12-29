import AVFoundation
import Foundation
struct Problem:Error {let text:String;init(_ s:String){text=s}}
@main struct CheckAudio {
    static func main() async throws {
        let path = CommandLine.arguments[1]
        let movie=AVURLAsset(url: URL(fileURLWithPath:path))
        let tracks=try await movie.loadTracks(withMediaType:.audio)
        guard tracks.count==1 else {throw Problem("Need one audio track")}
        let track=tracks[0]
        let reader=try AVAssetReader(asset:movie)
        let pcm=AVAssetReaderTrackOutput(track:track,outputSettings:[
            AVFormatIDKey:kAudioFormatLinearPCM,AVLinearPCMIsFloatKey:true,
            AVLinearPCMIsNonInterleaved:false,AVLinearPCMBitDepthKey:32,
            AVNumberOfChannelsKey:2, AVSampleRateKey:48000.0])
        reader.add(pcm)
        guard reader.startReading() else {throw reader.error ?? Problem("Read failed")}
        let out=FileHandle.standardOutput
        var total=0
        while try autoreleasepool(invoking:{ () throws -> Bool in
            guard let chunk=pcm.copyNextSampleBuffer() else {return false}
            let n=CMSampleBufferGetNumSamples(chunk)
            guard let block=CMSampleBufferGetDataBuffer(chunk), n>0, CMBlockBufferGetDataLength(block)==8*n else {
                throw Problem("Unexpected PCM")
            }
            var rows=Data(count:8*n)
            guard rows.withUnsafeMutableBytes({ CMBlockBufferCopyDataBytes(block,atOffset:0,
                dataLength:$0.count,destination:$0.baseAddress!) }) == 0 else {throw Problem("Bad data")}
            try out.write(contentsOf:rows)
            total+=n
            return true
        }) {}
        guard reader.status == .completed, total>0 else {throw Problem("Incomplete audio")}
    }
}
