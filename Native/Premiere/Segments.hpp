#pragma once
#include <PrSDKVideoSegmentSuite.h>
#include <PrSDKSmartRenderingSuite.h>
#include <PrSDKStringSuite.h>
#include "Suite.hpp"
#include "BloodStream.h"
#include <vector>
#include <string>
#include <cstdio>

namespace blood {
struct SourceSpan {
    int64_t sequenceIn,sequenceOut,offset,clipIn,clipOut,sourceIn,sourceOut;
    std::string file;
    csSDK_int32 nativeClip=0;
    int64_t nativeDuration=0;
};
}
#include "Graph.hpp"
namespace blood {
struct Segments {
    const PrSDKStringSuite* strings=nullptr;
    std::vector<SourceSpan> spans;
    bool refused=false;
    csSDK_int32 nativeClip=0;
    static void append(void* context,PrClipSegmentInfo* clip){
        auto& self=*static_cast<Segments*>(context);
        if(self.refused)return;
        try{
            if(self.spans.size()>=2048 || !clip){self.refused=true;return;}
            csSDK_uint32 cap=8192;
            std::vector<prUTF8Char> name(cap+1);
            auto rc=self.strings->CopyToUTF8String(&clip->mClipPath,name.data(),&cap);
            if(std::getenv("BLOOD_PLUGIN_TRACE") && self.spans.size()<10)
                std::fprintf(stderr,"[Blood/Pr] Segment %d: timeline [%lld,%lld) offset %lld clip [%lld,%lld) media [%lld,%lld) path_status %d\n",
                    clip->mClipID,clip->mSegmentStartTime,clip->mSegmentEndTime,clip->mSegmentOffset,
                    clip->mClipStartTime,clip->mClipEndTime,clip->mMediaStartTime,clip->mMediaEndTime,int(rc));
            if(rc || !name[0] || cap>8192){self.refused=true;return;}
            self.spans.push_back({clip->mSegmentStartTime,clip->mSegmentEndTime,clip->mSegmentOffset,clip->mClipStartTime,
                clip->mClipEndTime,clip->mMediaStartTime,clip->mMediaEndTime,reinterpret_cast<const char*>(name.data())});
        } catch(...) {self.refused=true;}
    }
    bool covers(PrTime start,PrTime stop,PrTime tick,bool multiple=false)const{
        if(refused || spans.empty() || spans.size()>256 || tick<=0 || start<0 || stop<=start)return false;
        PrTime next=start;
        for(const auto& span:spans){
            if((!multiple && span.file!=spans[0].file) || span.file.empty() || span.file.front()!='/')return false;
            // Restrict this path to an unambiguous, complete series of full clips.
            if(span.clipIn!=span.sequenceIn || span.clipOut!=span.sequenceOut ||
                (span.offset!=0 && span.offset!=span.sourceIn))return false;
            int64_t n=be_stream_cut(tick,next,stop,span.sequenceIn,span.sequenceOut,span.sourceIn,span.sourceOut);
            if(benc_last_trap_code() || n<=0)return false;
            next=span.sequenceOut;
        }
        return next==stop;
    }
    bool inspect(SPBasicSuite* b,PrTimelineID timeline,PrTime step,PrPixelFormat fmt,PrSDKColorSpaceID color,PrTime start,PrTime end,csSDK_int32 width,csSDK_int32 height){
        try{
            Suite<PrSDKVideoSegmentSuite> segments(b,kPrSDKVideoSegmentSuite,kPrSDKVideoSegmentSuiteVersion);
            Suite<PrSDKSmartRenderingSuite> smart(b,kPrSDKSmartRenderingSuite,kPrSDKSmartRenderingSuiteVersion);
            Suite<PrSDKStringSuite> text(b,kPrSDKStringSuite,kPrSDKStringSuiteVersion);
            csSDK_int32 id=0;
            if(!segments->AcquireVideoSegmentsID || !segments->ReleaseVideoSegmentsID ||
               !smart->BuildColorManagedSmartRenderSegmentListNoPreviewFiles || !text->CopyToUTF8String ||
               segments->AcquireVideoSegmentsID(timeline,&id))return false;
            struct Owner{const PrSDKVideoSegmentSuite* table;csSDK_int32 id;~Owner(){table->ReleaseVideoSegmentsID(id);}} free{segments.operator->(),id};
            strings=text.operator->();
            spans.clear();refused=false;
            auto status=smart->BuildColorManagedSmartRenderSegmentListNoPreviewFiles(append,this,id,step,fmt,color);
            strings=nullptr;
            if(std::getenv("BLOOD_PLUGIN_TRACE"))std::fprintf(stderr,"[Blood/Pr] Smart segments status %d count %zu\n",int(status),spans.size());
            if(status || refused)return false;
            if(!spans.empty())return true;
            if(start!=0)return false;
            Suite<PrSDKColorManagementSuite> colors(b,kPrSDKColorManagementSuite,kPrSDKColorManagementSuiteVersion);
            cuts::Reader graph{segments.operator->(),colors.operator->(),step,end,width,height,spans};
            if(!graph.inspect(timeline,id,color) || graph.clip<=0 || graph.clip>INT32_MAX)return false;
            nativeClip=csSDK_int32(graph.clip);
            return true;
        }catch(const MissingSuite& m){
            if(std::getenv("BLOOD_PLUGIN_TRACE"))std::fprintf(stderr,"[Blood/Pr] Smart service unavailable %s\n",m.name);
            return false;
        }
    }
};
}
