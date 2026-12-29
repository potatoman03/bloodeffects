// AVFoundation checks for both source reuse and fresh encoding.
// Compressed cuts preserve decoder order. A two-picture lead is allowed
// only on natural edit lists with complete, independently decodable spans.
#import <AVFoundation/AVFoundation.h>
#include "Compressed.hpp"
#include <algorithm>
#include <sys/stat.h>
#include <sys/mount.h>
#include <cmath>
#include <cstring>
#include <vector>
#include "../../Encoder/native/match_kernel.h"

namespace blood {
static bool checkedSample(CMSampleBufferRef sample,bool first);
struct Compressed::Impl {
    AVURLAsset* asset=nil;
    AVAssetTrack* video=nil;
    AVAssetReader* reader=nil;
    AVAssetReaderTrackOutput* packets=nil;
    CMVideoFormatDescriptionRef description=nullptr;
    std::string path;
    struct stat stamp{};
    Plan p{};
    int64_t start=0,stop=0,at=0,lead=0;
    CMTime time(int64_t frame)const{return CMTimeMake(frame*p.scale,int32_t(p.fps));}
    int64_t frame(CMTime t)const{
        if(!CMTIME_IS_NUMERIC(t) || t.epoch || t.value<0 || t.timescale<=0 || CMTIME_HAS_BEEN_ROUNDED(t))return -1;
        CMTime exact=CMTimeConvertScale(t,int32_t(p.fps),kCMTimeRoundingMethod_Default);
        if(!CMTIME_IS_NUMERIC(exact) || CMTIME_HAS_BEEN_ROUNDED(exact) || exact.value%p.scale)return -1;
        return exact.value/p.scale;
    }
    bool naturalDelay(CMTimeMapping mapping) const;
    ~Impl(){
        if(reader.status==AVAssetReaderStatusReading)[reader cancelReading];
        if(description)CFRelease(description);
    }
};
Compressed::Compressed():impl(std::make_unique<Impl>()){}
Compressed::~Compressed(){@autoreleasepool{impl.reset();}}
bool Compressed::fail(const char* why){if(message.empty())message=why;return false;}
CMVideoFormatDescriptionRef Compressed::format()const{return impl->description;}
bool Compressed::unchanged()const{
    const auto& a=impl->stamp;struct stat b{};
    return !impl->path.empty() && !lstat(impl->path.c_str(),&b) && S_ISREG(b.st_mode) &&
        a.st_dev==b.st_dev && a.st_ino==b.st_ino && a.st_size==b.st_size &&
        a.st_mtimespec.tv_sec==b.st_mtimespec.tv_sec && a.st_mtimespec.tv_nsec==b.st_mtimespec.tv_nsec &&
        a.st_ctimespec.tv_sec==b.st_ctimespec.tv_sec && a.st_ctimespec.tv_nsec==b.st_ctimespec.tv_nsec;
}
static bool tag(CMFormatDescriptionRef f,CFStringRef key,CFTypeRef expected){
    auto value=CMFormatDescriptionGetExtension(f,key);
    return value && CFEqual(value,expected);
}
static bool compatible(CMVideoFormatDescriptionRef f,const Plan& p,bool fresh){
    if(!f || CMFormatDescriptionGetMediaSubType(f)!=kCMVideoCodecType_H264)return false;
    const auto coded=CMVideoFormatDescriptionGetDimensions(f);
    const auto shown=CMVideoFormatDescriptionGetPresentationDimensions(f,true,true);
    auto crop=CMVideoFormatDescriptionGetCleanAperture(f,true);
    if(coded.width!=p.width || coded.height!=p.height || shown.width!=p.width || shown.height!=p.height ||
       crop.origin.x || crop.origin.y || crop.size.width!=p.width || crop.size.height!=p.height)return false;
    auto color=[&](CFStringRef key,CFStringRef expected){
        auto value=CMFormatDescriptionGetExtension(f,key);
        return value?bool(CFEqual(value,expected)):fresh;
    };
    if(!color(kCMFormatDescriptionExtension_ColorPrimaries,kCMFormatDescriptionColorPrimaries_ITU_R_709_2) ||
        !color(kCMFormatDescriptionExtension_TransferFunction,kCMFormatDescriptionTransferFunction_ITU_R_709_2) ||
        !tag(f,kCMFormatDescriptionExtension_YCbCrMatrix,kCMFormatDescriptionYCbCrMatrix_ITU_R_709_2) ||
        tag(f,kCMFormatDescriptionExtension_FullRangeVideo,kCFBooleanTrue))return false;
    auto fields=(__bridge NSNumber*)CMFormatDescriptionGetExtension(f,kCMFormatDescriptionExtension_FieldCount);
    if(fields && fields.integerValue!=1)return false;
    const uint8_t *sps=nullptr,*pps=nullptr;
    size_t size=0,count=0;int n=0;
    if(CMVideoFormatDescriptionGetH264ParameterSetAtIndex(f,0,&sps,&size,&count,&n) || n!=4 ||
        count!=2 || size<4 || !sps || (sps[0]&31)!=7 || (sps[1]!=77 && sps[1]!=100))return false;
    if(CMVideoFormatDescriptionGetH264ParameterSetAtIndex(f,1,&pps,&size,nullptr,nullptr) ||
        !size || !pps || (pps[0]&31)!=8)return false;
    return true;
}
// Synchronous metadata access is confined to the host's file-export callback.
// The reader never opens an external URL or copies an MP4 metadata track.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
// With B pictures the MP4 edit list can translate positive media PTS
// to movie time zero. AVAssetReader's decoded frames use the movie clock.
// Prove that the edit removes only decoder lead before trusting that clock.
// A speed or trim edit must not be interpreted as decoder lead.
bool Compressed::Impl::naturalDelay(CMTimeMapping map) const {
    int64_t lead=frame(map.source.start);
    int64_t duration=frame(video.timeRange.duration);
    if(lead<1 || lead>4 || frame(map.target.start)!=0 || duration<3 ||
       frame(map.source.duration)!=duration || frame(map.target.duration)!=duration)return false;
    AVAssetReader *r=[[AVAssetReader alloc]initWithAsset:asset error:nil];
    AVAssetReaderTrackOutput *o=[[AVAssetReaderTrackOutput alloc]initWithTrack:video outputSettings:nil];
    o.alwaysCopiesSampleData=NO;
    if(!o || ![r canAddOutput:o])return false;
    [r addOutput:o];
    if(![r startReading])return false;
    struct End{AVAssetReader *r;~End(){if(r.status==AVAssetReaderStatusReading)[r cancelReading];}}end{r};
    int index=0;
    int64_t last=-1;
    for(int i=0;i<40 && index<32;i++){
        CMSampleBufferRef sample=[o copyNextSampleBuffer];
        if(!sample)return false;
        struct Drop{CMSampleBufferRef s;~Drop(){CFRelease(s);}}drop{sample};
        if(!CMSampleBufferGetNumSamples(sample) && !CMSampleBufferGetTotalSampleSize(sample))continue;
        if(!CMSampleBufferDataIsReady(sample) || CMSampleBufferGetNumSamples(sample)!=1 ||
           frame(CMSampleBufferGetDecodeTimeStamp(sample))!=index ||
           frame(CMSampleBufferGetDuration(sample))!=1)return false;
        auto presented=frame(CMSampleBufferGetPresentationTimeStamp(sample));
        if(presented<lead || presented-lead>=duration ||
           (!index && (presented!=lead || !checkedSample(sample,true))))return false;
        auto flags=CMSampleBufferGetSampleAttachmentsArray(sample,false);
        if(flags && CFArrayGetCount(flags)){
            auto a=(CFDictionaryRef)CFArrayGetValueAtIndex(flags,0);
            if(CFDictionaryGetValue(a,kCMSampleAttachmentKey_DoNotDisplay)==kCFBooleanTrue)return false;
        }
        if(presented<last)return true;
        last=presented;index++;
    }
    return false;
}
bool Compressed::open(const std::string& path,const Plan& target,bool fresh){
    @autoreleasepool{
        auto& s=*impl;
        if(!message.empty() || !s.path.empty() || path.empty() || path.front()!='/' || path.find('\0')!=std::string::npos)
            return fail("Choose one local H.264 movie.");
        Plan check=target;
        if(be_stream_start(&check)!=1 || benc_last_trap_code())return fail("Invalid source timing.");
        s.path=path;s.p=target;
        struct statfs fs{};
        if(lstat(path.c_str(),&s.stamp) || !S_ISREG(s.stamp.st_mode) || s.stamp.st_size<8 ||
            statfs(path.c_str(),&fs) || !(fs.f_flags&MNT_LOCAL))return fail("The source must be a regular file on a local disk.");
        NSURL* url=[NSURL fileURLWithFileSystemRepresentation:path.c_str() isDirectory:NO relativeToURL:nil];
        NSString* ext=url.pathExtension.lowercaseString;
        if(![ext isEqual:@"mov"] && ![ext isEqual:@"mp4"] && ![ext isEqual:@"m4v"])return fail("Choose an MP4, MOV or M4V.");
        s.asset=[AVURLAsset URLAssetWithURL:url options:@{AVURLAssetReferenceRestrictionsKey:@(AVAssetReferenceRestrictionForbidAll),
            AVURLAssetShouldSupportAliasDataReferencesKey:@NO,AVURLAssetPreferPreciseDurationAndTimingKey:@YES}];
        NSArray<AVAssetTrack*>* tracks=[s.asset tracksWithMediaType:AVMediaTypeVideo];
        if(tracks.count!=1 || s.asset.hasProtectedContent || !s.asset.isReadable)return fail("Need a readable, single-video-track source.");
        s.video=tracks.firstObject;
        if(!CGAffineTransformIsIdentity(s.video.preferredTransform) || s.video.formatDescriptions.count!=1 ||
            s.frame(s.video.timeRange.start)!=0 || s.frame(s.video.timeRange.duration)<1 ||
            s.frame(s.video.minFrameDuration)!=1 || s.video.segments.count!=1)
            return fail("The video must start at zero and match the sequence rate, without rotation or internal edits.");
        auto mapping=s.video.segments.firstObject.timeMapping;
        const bool linear=CMTimeRangeEqual(mapping.source,mapping.target) && s.frame(mapping.source.start)==0;
        if(!linear){
            if(!s.naturalDelay(mapping))
                return fail("Edited or retimed source tracks need a full export.");
            s.lead=s.frame(mapping.source.start);
            if(!fresh && s.lead!=2)
                return fail("Unsupported B-frame delay for packet reuse. Choose Match cuts.");
        }
        auto desc=(__bridge CMVideoFormatDescriptionRef)s.video.formatDescriptions.firstObject;
        if(!compatible(desc,target,fresh))return fail("Use a matching square-pixel, limited-range Rec. 709 H.264 Main or High file.");
        s.description=(CMVideoFormatDescriptionRef)CFRetain(desc);
        return unchanged() || fail("Source changed during inspection.");
    }
}
bool Compressed::begin(int64_t first,int64_t count){
    @autoreleasepool {
        auto& s=*impl;
        if(!message.empty() || !s.description || s.at!=s.stop || first<0 || first>100000000 ||
            count<1 || count>100000000-first || first+count>s.frame(s.video.timeRange.duration) || !unchanged())
            return fail("Source span is invalid or the movie has changed.");
        if(s.reader.status==AVAssetReaderStatusReading)[s.reader cancelReading];
        s.packets=nil;s.reader=nil;
        NSError* error=nil;
        s.reader=[[AVAssetReader alloc]initWithAsset:s.asset error:&error];
        s.reader.timeRange=CMTimeRangeMake(s.time(first),s.time(count));
        s.packets=[AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:s.video outputSettings:nil];
        s.packets.alwaysCopiesSampleData=NO;
        if(!s.reader || !s.packets || ![s.reader canAddOutput:s.packets])return fail("The source sample table could not be opened.");
        [s.reader addOutput:s.packets];
        if(![s.reader startReading])return fail("Cannot seek to the selected cut.");
        s.start=s.at=first;s.stop=first+count;
        return true;
    }
}
// Verify real rendered pixels as well as the segment description. A wrong
// offset, proxy, resize, color transform or overlay at any witness fails closed.
bool Compressed::matches(int64_t frame,const Planar& host,const NativePicture* decoded){
    @autoreleasepool {
        const auto& s=*impl;
        if(!s.description || !host.y || !host.cb || frame<0 || frame>=s.frame(s.video.timeRange.duration) ||
            (host.interleaved ? (!decoded || host.cr || host.crPitch || be_stream_valid_nv12(s.p.width,host.yPitch,host.cbPitch)!=1)
                              : (!host.cr || be_stream_valid420(s.p.width,host.yPitch,host.cbPitch,host.crPitch)!=1)) || benc_last_trap_code())
            return fail("Invalid cut boundary or host frame.");
        NSError* error=nil;
        AVAssetReader* r=[[AVAssetReader alloc]initWithAsset:s.asset error:&error];
        r.timeRange=CMTimeRangeMake(s.time(frame),s.time(1));
        NSDictionary* format=@{(__bridge NSString*)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)};
        AVAssetReaderTrackOutput* pictures=[AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:s.video outputSettings:format];
        pictures.alwaysCopiesSampleData=NO;
        if(!r || !pictures || ![r canAddOutput:pictures])return fail("Cannot check the source picture.");
        [r addOutput:pictures];
        if(![r startReading])return fail("Cannot seek to the original picture.");
        CMSampleBufferRef test=[pictures copyNextSampleBuffer];
        if(!test)return fail("Incomplete source picture.");
        struct Release{CMSampleBufferRef ref;~Release(){CFRelease(ref);}}release{test};
        auto im=CMSampleBufferGetImageBuffer(test);
        size_t w=s.p.width,h=s.p.height;
        if(!im || s.frame(CMSampleBufferGetPresentationTimeStamp(test))!=frame ||
            CVPixelBufferGetWidth(im)!=w || CVPixelBufferGetHeight(im)!=h ||
            CVPixelBufferGetPixelFormatType(im)!=kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
            CVPixelBufferGetPlaneCount(im)!=2 || CVPixelBufferLockBaseAddress(im,kCVPixelBufferLock_ReadOnly))
            return fail("The source and timeline do not have the same frame layout or time.");
        struct Unlock{CVPixelBufferRef buf;~Unlock(){CVPixelBufferUnlockBaseAddress(buf,kCVPixelBufferLock_ReadOnly);}}unlock{im};
        const auto y=(const uint8_t*)CVPixelBufferGetBaseAddressOfPlane(im,0),uv=(const uint8_t*)CVPixelBufferGetBaseAddressOfPlane(im,1);
        auto dy=CVPixelBufferGetBytesPerRowOfPlane(im,0),duv=CVPixelBufferGetBytesPerRowOfPlane(im,1);
        if(!y || !uv || dy<w || duv<w)return fail("Missing picture plane.");
        const auto mismatch="The source differs from Premiere. Choose Render with effects.";
        if(decoded){
            // Compare Premiere's native source decode to Apple's decode byte for
            // byte. The RGB working-space render is checked separately below.
            if(!decoded->y || !decoded->uv || decoded->yPitch<int(w) || decoded->uvPitch<int(w) ||
               decoded->yPitch>1048576 || decoded->uvPitch>1048576)return fail("Invalid source pitch.");
            for(size_t i=0;i<h;i++)
                if(memcmp(decoded->y+i*decoded->yPitch,y+i*dy,w))return fail("Premiere and Apple disagree on the source luma.");
            for(size_t i=0;i<h/2;i++)
                if(memcmp(decoded->uv+i*decoded->uvPitch,uv+i*duv,w))return fail("Premiere and Apple disagree on the source chroma.");
            if(std::getenv("BLOOD_PLUGIN_TRACE"))std::fprintf(stderr,"[Blood/Pr] Exact native picture %lld.\n",(long long)frame);
            if(host.interleaved){
                // With a single NV12 request Premiere uses its export conversion.
                // Compare all Y and UV bytes to the same Rec.709 transform the
                // worker applies. Keep only three output rows, even for UHD.
                MatchFrame expected{y,uv,nullptr,nullptr,dy,duv,w,w,int(w),int(h),MATCH_PR};
                std::vector<uint8_t> temp(w*3);
                for(size_t i=0;i<h/2;i++){
                    auto dst=temp.data(),out=dst+2*w;
                    match_pair_rows(&expected,int(i),0,dst,out);
                    auto y0=host.y+ptrdiff_t(2*i)*host.yPitch;
                    if(memcmp(y0,dst,w) || memcmp(y0+host.yPitch,dst+w,w) ||
                       memcmp(host.cb+ptrdiff_t(i)*host.cbPitch,out,w))return fail(mismatch);
                }
                if(std::getenv("BLOOD_PLUGIN_TRACE"))std::fprintf(stderr,"[Blood/Pr] Exact 709 export picture %lld.\n",(long long)frame);
                return true;
            }
            // A host returning the legacy three-plane format must match
            // the source byte for byte. It receives no color tolerance.

        }
        for(size_t i=0;i<h;i++)
            if(memcmp(host.y+ptrdiff_t(i)*host.yPitch,y+i*dy,w))return fail(mismatch);
        for(size_t i=0;i<h/2;i++){
            const auto u=host.cb+ptrdiff_t(i)*host.cbPitch,v=host.cr+ptrdiff_t(i)*host.crPitch,row=uv+i*duv;
            for(size_t j=0;j<w/2;j++)if(row[j*2]!=u[j] || row[j*2+1]!=v[j])return fail(mismatch);
        }
        return true;
    }
}
#pragma clang diagnostic pop
// Accept length-prefixed AVC access units only. A key flag alone does not
// guarantee that the picture can be decoded independently of the previous shot.
static bool checkedSample(CMSampleBufferRef sample,bool first){
    CFArrayRef entries=CMSampleBufferGetSampleAttachmentsArray(sample,false);
    if(first && entries && CFArrayGetCount(entries)){
        auto flags=(CFDictionaryRef)CFArrayGetValueAtIndex(entries,0);
        if(CFDictionaryGetValue(flags,kCMSampleAttachmentKey_NotSync)==kCFBooleanTrue ||
           CFDictionaryGetValue(flags,kCMSampleAttachmentKey_PartialSync)==kCFBooleanTrue)return false;
    }
    CMBlockBufferRef bytes=CMSampleBufferGetDataBuffer(sample);
    if(!bytes)return false;
    size_t n=CMBlockBufferGetDataLength(bytes);
    if(!n || n>32*1024*1024)return false;
    unsigned picture=0;
    for(size_t pos=0;pos<n;){
        uint8_t prefix[5]{};
        if(n-pos<5 || CMBlockBufferCopyDataBytes(bytes,pos,5,prefix))return false;
        size_t unit=size_t(prefix[0])<<24 | size_t(prefix[1])<<16 | size_t(prefix[2])<<8 | prefix[3];
        if(!unit || unit>n-pos-4 || (prefix[4]&128))return false;
        unsigned type=prefix[4]&31;
        if(type==1 || type==5){
            if(unit<2 || (picture && picture!=type) || (type==5 && !(prefix[4]&0x60)))return false;
            picture=type;
        }else if(type==7 || type==8){
            // Premiere repeats AVC headers at independent pictures. Accept
            // them only when identical to this sample description. A changed
            // parameter set would affect decoding after a splice.
            auto desc=CMSampleBufferGetFormatDescription(sample);
            const uint8_t* expected=nullptr;
            size_t length=0,count=0;
            int field=0;
            if(!desc || picture || unit>65535 ||
               CMVideoFormatDescriptionGetH264ParameterSetAtIndex(desc,type-7,&expected,&length,&count,&field) ||
               !expected || length!=unit || count!=2 || field!=4)return false;
            uint8_t block[512];
            for(size_t offset=0;offset<length;){
                auto chunk=std::min(length-offset,sizeof(block));
                if(CMBlockBufferCopyDataBytes(bytes,pos+4+offset,chunk,block) ||
                   std::memcmp(expected+offset,block,chunk))return false;
                offset+=chunk;
            }
        }else if(type!=6 && type!=9 && type!=12)return false;
        pos+=4+unit;
    }
    return first?picture==5:picture!=0;
}
bool Compressed::next(Movie& writer){
    @autoreleasepool {
        auto& s=*impl;
        if(!message.empty() || s.at>=s.stop || !s.packets)return fail("No remaining source picture.");
        // AVAssetReader may emit format-free reset markers at edit boundaries.
        CMSampleBufferRef sample=nullptr;
        for(int marker=0; marker<8;marker++){
            sample=[s.packets copyNextSampleBuffer];
            if(!sample)return fail("The source ended early.");
            if(CMSampleBufferGetNumSamples(sample) || CMSampleBufferGetTotalSampleSize(sample))break;
            CFRelease(sample);sample=nullptr;
        }
        if(!sample)return fail("Unexpected marker sequence in the source.");
        struct Release{CMSampleBufferRef ref;~Release(){CFRelease(ref);}}release{sample};
        if(!CMSampleBufferDataIsReady(sample) || CMSampleBufferGetNumSamples(sample)!=1 ||
            !CMSampleBufferGetFormatDescription(sample) || !CMFormatDescriptionEqual(CMSampleBufferGetFormatDescription(sample),s.description))
            return fail("Sample format changed during the cut.");
        auto pts=CMSampleBufferGetPresentationTimeStamp(sample);
        auto dts=CMSampleBufferGetDecodeTimeStamp(sample);
        if(!s.lead && CMTIME_IS_VALID(dts) && (!CMTIME_IS_NUMERIC(dts) || CMTimeCompare(pts,dts)!=0))
            return fail("The stream uses an unsupported presentation shift. Choose Match cuts.");
        auto attachments=CMSampleBufferGetSampleAttachmentsArray(sample,false);
        if(attachments && CFArrayGetCount(attachments)){
            auto first=(CFDictionaryRef)CFArrayGetValueAtIndex(attachments,0);
            if(CFDictionaryGetValue(first,kCMSampleAttachmentKey_DoNotDisplay)==kCFBooleanTrue)
                return fail("This cut starts between independent H.264 pictures. Choose Match cuts.");
        }
        const bool first=s.at==s.start;
        if(!checkedSample(sample,first))return fail("Need an independent IDR at every cut and unchanged AVC headers. Choose Match cuts.");
        const bool idr=first;
        const auto duration=s.frame(CMSampleBufferGetDuration(sample));
        auto presented=s.frame(pts);
        if(s.lead){
            const auto& clock=writer.plan();
            presented=be_stream_closed_pts(s.start,s.stop,s.at,s.frame(dts),presented,duration,s.lead,clock.next_picture,idr);
            if(benc_last_trap_code() || presented<0 || (first && (clock.sequence_pts!=clock.next_picture || clock.sequence_mask)))
                return fail("The cut needs pictures outside its boundaries. Choose Match cuts.");
        }
        if(!writer.packet(sample,s.at,presented,duration,first,idr,s.lead!=0))
            return fail(writer.error().c_str());
        s.at++;
        if(s.lead && s.at==s.stop){
            const auto& clock=writer.plan();
            if(clock.sequence_pts!=clock.next_picture || clock.sequence_mask)
                return fail("A B-frame crosses the end of this shot. Choose Match cuts.");
            // A preroll or dependency beyond the requested range may be
            // attached after its visible pictures. Only timing markers may remain.
            bool ended=false;
            for(int marker=0;marker<8;marker++){
                CMSampleBufferRef extra=[s.packets copyNextSampleBuffer];
                if(!extra){ended=true;break;}
                bool empty=!CMSampleBufferGetNumSamples(extra) && !CMSampleBufferGetTotalSampleSize(extra);
                CFRelease(extra);
                if(!empty)return fail("The decoder needs an extra picture at this cut. Choose Match cuts.");
            }
            if(!ended || s.reader.status!=AVAssetReaderStatusCompleted)
                return fail("Cannot confirm the end of a B-frame cut.");
        }
        return true;
    }
}
}
