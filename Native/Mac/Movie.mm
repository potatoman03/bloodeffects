// Bounded memory adapter. Blood owns rate policy, output order, audio and time.
#import <AVFoundation/AVFoundation.h>
#import <VideoToolbox/VideoToolbox.h>
#import <Accelerate/Accelerate.h>
#import <AudioToolbox/AudioToolbox.h>
#import <CoreVideo/CoreVideo.h>
#include "Movie.hpp"
#include <arm_neon.h>
#include <chrono>
#include <vector>
#include <algorithm>
#include <numeric>
#include <unistd.h>
#include <sys/stat.h>
#include <stdio.h>
#include <errno.h>

#include "MatchRGB.hpp"
#include "AdobeMix.hpp"
#include "FrontIndex.hpp"

namespace blood {
using namespace std::chrono;
static std::string description(NSString* s) {
    const char *p = [s UTF8String];
    return p ? p : "Unexpected system error.";
}
struct Movie::Impl {
    AVAssetWriter *out = nil;
    AVAssetWriterInput *pictures = nil, *sound = nil;
    AVAssetWriterInputPixelBufferAdaptor *adapter = nil;
    NSDictionary *limit = nil;
    CMAudioFormatDescriptionRef pcm = nullptr;
    vImage_ARGBToYpCbCr convert{};
    std::vector<uint8_t> row;
    std::string target, file, folder;
    bool quality = false;
    int metadataBytes=0;
    size_t reservation=0;
    AdobeMix mix;
    bool closed = false, copying = false, deferEnd = false, mayExtend = false;
    ~Impl(){
        clean();
        if (pcm) CFRelease(pcm);
    }
    void clean(){
        if (closed) return;
        closed = true;
        if (out.status == AVAssetWriterStatusWriting) [out cancelWriting];
        adapter = nil; pictures = nil; sound = nil; out = nil;
        mix.clean();
        if (!file.empty()) unlink(file.c_str());
        if (!folder.empty()) rmdir(folder.c_str());
    }
    bool ready(AVAssetWriterInput *input){
        auto deadline = steady_clock::now()+seconds(15);
        while (!input.readyForMoreMediaData) {
            if (out.status != AVAssetWriterStatusWriting || steady_clock::now()>=deadline) return false;
            usleep(300);
        }
        return out.status == AVAssetWriterStatusWriting;
    }
    bool begin(Movie& movie,const std::string& path,Plan& p,CMVideoFormatDescriptionRef format,bool constantRate){
        if (path.empty() || path.front()!='/' || path.back()=='/' || path.find('\0')!=std::string::npos)
            return movie.fail("Choose a local MP4 destination.");
        struct stat st{};
        if (!lstat(path.c_str(),&st) || errno!=ENOENT)
            return movie.fail("Choose a new output filename. Existing files are never replaced.");
        target = path;
        std::string work = path.substr(0,path.rfind('/')+1)+".blood-export.XXXXXX";
        if (!mkdtemp(work.data())) return movie.fail("Could not create a private export folder.");
        folder=work;
        if(!mix.begin(movie,folder,p))return false;
        file=folder+"/video.mp4";
        NSURL *url = [NSURL fileURLWithFileSystemRepresentation:file.c_str() isDirectory:NO relativeToURL:nil];
        NSError *error = nil;
        out = [[AVAssetWriter alloc] initWithURL:url fileType:AVFileTypeMPEG4 error:&error];
        if (!out) return movie.fail(description(error.localizedDescription));
        // Keep exact fractional frame boundaries and the declared audio
        // length in the movie timebase, including sub-second selections.
        int64_t timebase=std::lcm<int64_t>(p.fps,p.channels?p.sample_rate:600);
        out.movieTimeScale=int32_t(timebase<=INT32_MAX?timebase:p.fps);
        copying=(format!=nullptr);
        if(quality && (constantRate || copying))return movie.fail("Quality mode requires rendered frames and variable bitrate.");
        if(copying){
            if(CMFormatDescriptionGetMediaSubType(format)!=kCMVideoCodecType_H264)
                return movie.fail("Expected a compatible H.264 source.");
            pictures=[AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:nil sourceFormatHint:format];
            if(!pictures || ![out canAddInput:pictures]) return movie.fail("Cannot attach the source video.");
            pictures.mediaTimeScale=(int32_t)p.fps;
            pictures.expectsMediaDataInRealTime=YES;
        }else{
            NSString *control=constantRate ? (__bridge NSString*)kVTCompressionPropertyKey_ConstantBitRate : AVVideoAverageBitRateKey;
            NSMutableDictionary *properties=[@{
                control:@(p.video_bps), AVVideoMaxKeyFrameIntervalKey:@(p.key_interval),
                (__bridge NSString*)kVTCompressionPropertyKey_RealTime:@(!quality),
                AVVideoProfileLevelKey:AVVideoProfileLevelH264MainAutoLevel,
                AVVideoAllowFrameReorderingKey:@(quality),
                AVVideoExpectedSourceFrameRateKey:@(double(p.fps)/p.scale)
            } mutableCopy];
            if(!quality)
                properties[(__bridge NSString*)kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality]=@YES;
            NSDictionary *settings=@{
                AVVideoCodecKey: AVVideoCodecTypeH264, AVVideoWidthKey:@(p.width), AVVideoHeightKey:@(p.height),
                AVVideoEncoderSpecificationKey:@{(__bridge NSString*)kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder:@YES},
                AVVideoCompressionPropertiesKey:properties,
                AVVideoColorPropertiesKey:@{
                    AVVideoColorPrimariesKey:AVVideoColorPrimaries_ITU_R_709_2, AVVideoTransferFunctionKey:AVVideoTransferFunction_ITU_R_709_2,
                    AVVideoYCbCrMatrixKey:AVVideoYCbCrMatrix_ITU_R_709_2
                }};
            if (![out canApplyOutputSettings:settings forMediaType:AVMediaTypeVideo])
                return movie.fail("Hardware H.264 output is unavailable for this frame size.");
            pictures=[AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:settings];
            pictures.mediaTimeScale=(int32_t)p.fps;
            pictures.expectsMediaDataInRealTime=!quality;
            NSDictionary *attrs=@{
                (__bridge NSString*)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
                (__bridge NSString*)kCVPixelBufferWidthKey:@(p.width), (__bridge NSString*)kCVPixelBufferHeightKey:@(p.height),
                (__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey:@{}
            };
            adapter=[AVAssetWriterInputPixelBufferAdaptor assetWriterInputPixelBufferAdaptorWithAssetWriterInput:pictures sourcePixelBufferAttributes:attrs];
            limit=@{(__bridge NSString*)kCVPixelBufferPoolAllocationThresholdKey:@(quality?16:8)};
            if (!adapter || ![out canAddInput:pictures]) return movie.fail("Cannot attach the video track.");
        }
        [out addInput:pictures];
        if(p.channels && !mix.kbps){
            AudioStreamBasicDescription asbd{};
            asbd.mFormatID=kAudioFormatLinearPCM;
            asbd.mFormatFlags=kAudioFormatFlagsNativeFloatPacked;
            asbd.mChannelsPerFrame=UInt32(p.channels);
            asbd.mSampleRate=p.sample_rate;
            asbd.mBytesPerFrame=asbd.mBytesPerPacket=4*asbd.mChannelsPerFrame;
            asbd.mFramesPerPacket=1;
            asbd.mBitsPerChannel=32;
            if(CMAudioFormatDescriptionCreate(kCFAllocatorDefault,&asbd,0,nullptr,0,nullptr,nullptr,&pcm))
                return movie.fail("Cannot describe the audio source.");
            NSDictionary *aac=@{AVFormatIDKey:@(kAudioFormatMPEG4AAC),AVSampleRateKey:@(p.sample_rate),
                AVNumberOfChannelsKey:@(p.channels), AVEncoderBitRateKey:@(p.audio_bps),
                AVEncoderBitRateStrategyKey:AVAudioBitRateStrategy_Constant};
            if (![out canApplyOutputSettings:aac forMediaType:AVMediaTypeAudio]) return movie.fail("AAC is unavailable at this rate.");
            sound=[AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeAudio outputSettings:aac sourceFormatHint:pcm];
            sound.expectsMediaDataInRealTime=YES;
            if (![out canAddInput:sound]) return movie.fail("Cannot attach the audio track.");
            [out addInput:sound];
        }
        index::Placeholder prefix;
        if(!copying && reservation && !prefix.prepare(out))reservation=0;
        vImage_YpCbCrPixelRange range={16,128,235,240,235,16,240,16};
        if(!copying && !quality && vImageConvert_ARGBToYpCbCr_GenerateConversion(kvImage_ARGBToYpCbCrMatrix_ITU_R_709_2,&range,&convert,kvImageARGB8888,kvImage420Yp8_CbCr8,kvImageNoFlags))
            return movie.fail("Cannot configure Rec. 709 conversion.");
        if (![out startWriting]) return movie.fail("Could not start hardware encoding.");
        [out startSessionAtSourceTime:kCMTimeZero];
        if(!copying && reservation && !prefix.append(p,reservation))
            return movie.fail("Could not prepare space for the Premiere metadata.");
        if (!copying && !adapter.pixelBufferPool) return movie.fail("No hardware pixel buffer pool.");
        return true;
    }
    void flip(vImage_Buffer& plane, size_t width){
        row.resize(width);
        uint8_t* a=static_cast<uint8_t*>(plane.data);
        uint8_t* b=a+(plane.height-1)*plane.rowBytes;
        while(a<b){
            memcpy(row.data(),a,width);
            memcpy(a,b,width);
            memcpy(b,row.data(),width);
            a+=plane.rowBytes; b-=plane.rowBytes;
        }
    }
    bool copyPicture(CVPixelBufferRef buf, const void* data, size_t stride, Layout plan){
        if(CVPixelBufferGetPlaneCount(buf)!=2 || CVPixelBufferLockBaseAddress(buf,0)) return false;
        const auto w=CVPixelBufferGetWidth(buf), h=CVPixelBufferGetHeight(buf);
        vImage_Buffer rgba{const_cast<void*>(data),h,w,stride};
        vImage_Buffer y{CVPixelBufferGetBaseAddressOfPlane(buf,0),h,w,CVPixelBufferGetBytesPerRowOfPlane(buf,0)};
        vImage_Buffer uv{CVPixelBufferGetBaseAddressOfPlane(buf,1),h/2,w/2,CVPixelBufferGetBytesPerRowOfPlane(buf,1)};
        if(quality){
            renderRGB(static_cast<const uint8_t*>(data),ptrdiff_t(stride),plan,y,uv);
            CVPixelBufferUnlockBaseAddress(buf,0);
            return true;
        }
        const uint8_t bgra[]={3,2,1,0}, argb[]={0,1,2,3};
        const auto result=vImageConvert_ARGB8888To420Yp8_CbCr8(&rgba,&y,&uv,&convert,plan==Layout::ARGB?argb:bgra,kvImageNoFlags);
        if(!result && (plan==Layout::InvertedBGRA || plan==Layout::InvertedBGRX)){
            flip(y,w); flip(uv,w);
        }
        CVPixelBufferUnlockBaseAddress(buf,0);
        return result==kvImageNoError;
    }
    static bool pack420(CVPixelBufferRef buf,const Planar& image) {
        if(CVPixelBufferGetPlaneCount(buf)!=2 || CVPixelBufferLockBaseAddress(buf,0))return false;
        size_t w=CVPixelBufferGetWidth(buf),h=CVPixelBufferGetHeight(buf);
        auto y=static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buf,0));
        auto uv=static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buf,1));
        size_t pitch=CVPixelBufferGetBytesPerRowOfPlane(buf,0),uvPitch=CVPixelBufferGetBytesPerRowOfPlane(buf,1);
        bool ok=packNV12(image,y,uv,w,h,pitch,uvPitch);
        CVPixelBufferUnlockBaseAddress(buf,0);
        return ok;
    }
    bool submitPicture(Movie& job, const Plan& p, const void* data, int64_t stride, Layout layout, int64_t times,const Planar* yuv=nullptr){
        if(!ready(pictures)) return job.fail("Video encoder stalled.");
        CVPixelBufferRef raw=nullptr;
        auto until=steady_clock::now()+seconds(10);
        for(;;){
            CVReturn rc=CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(nullptr,adapter.pixelBufferPool,(__bridge CFDictionaryRef)limit,&raw);
            if(!rc && raw) break;
            if(rc!=kCVReturnWouldExceedAllocationThreshold || steady_clock::now()>=until || out.status!=AVAssetWriterStatusWriting)
                return job.fail("No free video surface in the bounded pool.");
            usleep(400);
        }
        struct Release { CVPixelBufferRef ref; ~Release(){CVPixelBufferRelease(ref);} } hold{raw};
        if(!(yuv ? pack420(raw,*yuv) : copyPicture(raw,data,size_t(stride),layout))) return job.fail("Pixel conversion failed.");
        for(int64_t i=0;i<times;i++){
            CMTime pts=CMTimeMake(p.present_time+i*p.present_step,(int32_t)p.fps);
            if(!ready(pictures) || ![adapter appendPixelBuffer:raw withPresentationTime:pts]) return job.fail("Video frame rejected.");
        }
        if(p.next_picture==p.frames && !deferEnd) [pictures markAsFinished];
        return true;
    }
    bool submitAudio(Movie& job, const Plan& p, int64_t frames, const void* samples, PCM layout, const float* right){
        size_t bytes=sizeof(float)*p.channels*frames;
        CMBlockBufferRef block=nullptr;
        if(CMBlockBufferCreateWithMemoryBlock(nullptr,nullptr,bytes,kCFAllocatorDefault,nullptr,0,bytes,kCMBlockBufferAssureMemoryNowFlag,&block))
            return job.fail("Unable to allocate interleaved audio.");
        struct Release{ CMBlockBufferRef ref; ~Release(){CFRelease(ref);} } owner{block};
        char* start=nullptr;
        size_t contiguous=0;
        if(CMBlockBufferGetDataPointer(block,0,&contiguous,nullptr,&start) || contiguous<bytes) return job.fail("Missing audio buffer.");
        float* data=reinterpret_cast<float*>(start);
        size_t n=bytes/sizeof(float);
        switch(layout){
        case PCM::Float: memcpy(data,samples,bytes); break;
        case PCM::PlanarFloat:
            if(p.channels==1) memcpy(data,samples,bytes);
            else {
                if(!right) return job.fail("Missing right channel.");
                for(int64_t i=0;i<frames;i++){
                    data[i*2]=static_cast<const float*>(samples)[i];
                    data[i*2+1]=right[i];
                }
            }
            break;
        case PCM::Short:
            for(size_t i=0;i<n;i++) data[i]=static_cast<const int16_t*>(samples)[i]*(1.f/32768);
            break;
        case PCM::UnsignedByte:
            for(size_t i=0;i<n;i++) data[i]=(int(static_cast<const uint8_t*>(samples)[i])-128)*(1.f/128);
            break;
        }
        if(mix.kbps)return mix.put(job,data,n);
        CMSampleBufferRef packet=nullptr;
        auto pts=CMTimeMake(p.audio_start,(int32_t)p.sample_rate);
        if(CMAudioSampleBufferCreateReadyWithPacketDescriptions(nullptr,block,pcm,frames,pts,nullptr,&packet))
            return job.fail("Cannot make an audio sample buffer.");
        bool ok=ready(sound) && [sound appendSampleBuffer:packet];
        CFRelease(packet);
        if(!ok) return job.fail("Audio encoder stalled or refused the mix.");
        if(p.next_sample==p.total_samples) [sound markAsFinished];
        return true;
    }
};
Movie::Movie():impl(std::make_unique<Impl>()){}
Movie::~Movie(){ @autoreleasepool { impl.reset(); } }
bool Movie::fail(const std::string& why){
    if(message.empty()){
        message=why;
        NSError *error=impl->out.error;
        if(error) message+=" "+description(error.localizedDescription)+" ("+std::to_string(error.code)+")";
    }
    return false;
}
void Movie::reserveForHost(int requested){
    if(!clock.state && !impl->closed)impl->metadataBytes=requested;
}
bool Movie::start(const std::string& path,Plan p,CMVideoFormatDescriptionRef format,bool constantRate,bool quality,int adobeKbps){
    @autoreleasepool {
        if(!message.empty() || clock.state!=0 || impl->closed) return fail("Movie already started.");
        clock=p;
        if(be_stream_start(&clock)!=1 || benc_last_trap_code()) return fail("Unsupported dimensions, rate, duration or audio configuration.");
        impl->quality=quality;
        impl->reservation=index::allowance(clock,impl->metadataBytes);
        impl->mix.kbps=adobeKbps;
        return impl->begin(*this,path,clock,format,constantRate);
    }
}
bool Movie::packet(CMSampleBufferRef sample,int64_t expected,int64_t actual,int64_t duration,bool first,bool idr,bool reordered){
    @autoreleasepool {
        if(!message.empty() || impl->closed || !impl->copying || !sample ||
            (reordered ? be_stream_reordered(&clock,clock.next_picture,actual,idr)
                       : be_stream_packet(&clock,clock.next_picture,expected,actual,duration,first,idr))!=1 || benc_last_trap_code())
            return fail(reordered ? "Invalid frame order in the matched export." :
                               "Copying needs exact timing, one picture per sample and an IDR at every cut.");
        CMSampleTimingInfo timing{};
        timing.duration=CMTimeMake(clock.present_step,(int32_t)clock.fps);
        timing.presentationTimeStamp=CMTimeMake(clock.present_time,(int32_t)clock.fps);
        timing.decodeTimeStamp=reordered ? CMTimeMake(clock.decode_time,(int32_t)clock.fps) : timing.presentationTimeStamp;
        CMSampleBufferRef changed=nullptr;
        if(impl->reservation && clock.next_picture==1){
            if(!idr || !(changed=index::padded(sample,timing,impl->reservation)))
                return fail("Cannot reserve space for the Premiere metadata.");
        }else if(CMSampleBufferCreateCopyWithNewTiming(nullptr,sample,1,&timing,&changed) || !changed)
            return fail("Could not retime the compressed picture.");
        bool ok=impl->ready(impl->pictures) && [impl->pictures appendSampleBuffer:changed];
        CFRelease(changed);
        if(!ok)return fail("The MP4 writer refused the compressed picture.");
        if(clock.next_picture==clock.frames)[impl->pictures markAsFinished];
        return true;
    }
}
bool Movie::permitPartialEnd(int64_t ticks,int64_t timebase){
    if(impl->copying || impl->closed || clock.state!=1 || clock.next_picture || impl->deferEnd)return false;
    impl->deferEnd=impl->mayExtend=be_stream_tail_frame(clock.frames,clock.fps,clock.scale,ticks,timebase)==1 && !benc_last_trap_code();
    return impl->deferEnd;
}
bool Movie::frame(int64_t index,int64_t count,const void* data,int64_t stride,int64_t bytes,Layout layout){
    @autoreleasepool {
        if(impl->mayExtend && index==clock.frames && index==clock.next_picture && count==1){
            impl->mayExtend=false;
            ++clock.frames;
        }
        if(!message.empty() || impl->closed || impl->copying || !data || be_stream_video(&clock,index,count,stride,bytes)!=1 || benc_last_trap_code())
            return fail("Unexpected frame number, repetition or pixel layout.");
        return impl->submitPicture(*this,clock,data,stride,layout,count);
    }
}
bool Movie::frame420(int64_t index,const Planar& planes,int64_t count){
    @autoreleasepool {
        if(!message.empty() || impl->closed || impl->copying || !planes.advance(clock,index,count))
            return fail("Unexpected planar frame, plane dimensions or order.");
        return impl->submitPicture(*this,clock,nullptr,0,Layout::BGRA,count,&planes);
    }
}
bool Movie::audio(int64_t index,int64_t n,const void* data,PCM layout,const float* right){
    @autoreleasepool {
        if(!message.empty() || impl->closed || !data || n>1048576 || be_stream_audio(&clock,index,n)!=1 || benc_last_trap_code())
            return fail("Unexpected sample number or length.");
        return impl->submitAudio(*this,clock,n,data,layout,right);
    }
}
void Movie::cancel(){
    @autoreleasepool { impl->clean(); }
}
bool Movie::finish(){
    @autoreleasepool {
        if(!message.empty() || impl->closed || be_stream_finish(&clock)!=1 || benc_last_trap_code())
            return fail("Refusing to publish incomplete video or audio.");
        if(impl->deferEnd)[impl->pictures markAsFinished];
        [impl->out endSessionAtSourceTime:CMTimeMake(clock.frames*clock.scale,(int32_t)clock.fps)];
        dispatch_semaphore_t done=dispatch_semaphore_create(0);
        [impl->out finishWritingWithCompletionHandler:^{dispatch_semaphore_signal(done);}];
        if(dispatch_semaphore_wait(done,dispatch_time(DISPATCH_TIME_NOW,90LL*NSEC_PER_SEC)) ||
           impl->out.status!=AVAssetWriterStatusCompleted) return fail("Could not finalize the MP4.");
        if(!index::complete(impl->file,impl->reservation,!impl->copying))
            return fail("Could not finalize the MP4 index. The temporary file was discarded.");
        auto &mix=impl->mix;
        if(mix.kbps && !mix.finish(*this,impl->folder,clock))return false;
        const auto& finalPath=mix.kbps ? mix.output : impl->file;
        if(renamex_np(finalPath.c_str(),impl->target.c_str(),RENAME_EXCL))
            return fail("Destination already exists or cannot be written. Use a new filename.");
        impl->clean();
        return true;
    }
}
}
