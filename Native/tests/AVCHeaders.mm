// Exercise the exact access-unit parser used by the compressed export path.
#import "../Mac/Compressed.mm"
#include <cassert>
#include <iostream>

int main(int argc,char** argv) {
    assert(argc==2);
    @autoreleasepool {
        auto url=[NSURL fileURLWithPath:[NSString stringWithUTF8String:argv[1]]];
        auto asset=[AVURLAsset URLAssetWithURL:url options:nil];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        auto track=[asset tracksWithMediaType:AVMediaTypeVideo].firstObject;
        CMFormatDescriptionRef fmt=(__bridge CMFormatDescriptionRef)track.formatDescriptions.firstObject;
#pragma clang diagnostic pop
        assert(fmt);
        using Bytes=std::vector<uint8_t>;
        Bytes headers;
        for(int i=0;i<2;i++){
            const uint8_t *values=nullptr;
            size_t count=0;
            assert(!CMVideoFormatDescriptionGetH264ParameterSetAtIndex(fmt,i,&values,&count,nullptr,nullptr));
            assert(count>2 && count<65536);
            headers.insert(headers.end(),{0,0,uint8_t(count>>8),uint8_t(count)});
            headers.insert(headers.end(),values,values+count);
        }
        // Minimal slice prefixes are sufficient for this structural test.
        const Bytes idr={0,0,0,2,0x65,0x80},p={0,0,0,2,0x41,0x80};
        auto joins=[](Bytes a,const Bytes& b){a.insert(a.end(),b.begin(),b.end());return a;};
        auto accepts=[&](Bytes data,bool first=true,bool sync=true){
            CMBlockBufferRef block=nullptr;
            CMSampleBufferRef sample=nullptr;
            const size_t n=data.size();
            assert(!CMBlockBufferCreateWithMemoryBlock(nullptr,data.data(),n,kCFAllocatorNull,nullptr,0,n,0,&block));
            CMSampleTimingInfo t{CMTimeMake(1,30),kCMTimeZero,kCMTimeZero};
            assert(!CMSampleBufferCreateReady(nullptr,block,fmt,1,1,&t,1,&n,&sample));
            if(!sync){
                auto a=CMSampleBufferGetSampleAttachmentsArray(sample,true);
                CFDictionarySetValue((CFMutableDictionaryRef)CFArrayGetValueAtIndex(a,0),kCMSampleAttachmentKey_NotSync,kCFBooleanTrue);
            }
            const bool ok=blood::checkedSample(sample,first);
            CFRelease(sample);CFRelease(block);
            return ok;
        };
        assert(accepts(idr) && accepts(joins(headers,idr)));
        assert(!accepts(p) && accepts(p,false,false));
        assert(!accepts(joins(headers,idr),true,false));
        assert(!accepts(joins(idr,p),false) && !accepts(joins(idr,headers),false));
        assert(!accepts(headers) && !accepts({0,0,0,9,0x65}));
        for(size_t n=0;n<headers.size();++n){
            Bytes corrupt=headers;corrupt[n]^=0x80;
            assert(!accepts(joins(corrupt,idr)));
            assert(!accepts(joins(corrupt,p),false));
        }
        std::cout<<"Repeated SPS/PPS accepted. All "<<headers.size()<<" single-byte changes rejected at boundaries and within groups.\n";
    }
}
