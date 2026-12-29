// Premiere exporter. A single menu selects the video path. Automatic
// verifies straight cuts and otherwise asks Premiere to render the sequence.
// Only 8-bit, square-pixel progressive Rec.709 frames are accepted.
#include <cmath>
#import <Foundation/Foundation.h>
#include <PrSDKExport.h>
#include <PrSDKExportInfoSuite.h>
#include <PrSDKExportParamSuite.h>
#include <PrSDKExportFileSuite.h>
#include <PrSDKExportProgressSuite.h>
#include <PrSDKErrorSuite.h>
#include <PrSDKClipRenderSuite.h>
#include <PrSDKExporterUtilitySuite.h>
#include <mutex>
#include <map>
#include <PrSDKSequenceRenderSuite.h>
#include <PrSDKSequenceAudioSuite.h>
#include <PrSDKPPixSuite.h>
#include <PrSDKPPix2Suite.h>
#include "Segments.hpp"
#include "Suite.hpp"
#include "Movie.hpp"
#include "Compressed.hpp"
#include "Fresh.hpp"
#include <numeric>
#include <vector>
#include <algorithm>
#include <array>
#include <memory>
#include <cstring>
#include <stdexcept>
#include <cstdio>

namespace {
using blood::Suite;
using blood::chars;
constexpr csSDK_uint32 kind=0x426c5234; // BlR4
constexpr csSDK_uint32 extensionID=0x426c5278; // BlRx
constexpr char modeName[]="BloodVideoMode";
enum class Mode : int { Automatic, Render, Match, Fast, Parallel, Constant, Reuse };
constexpr const char* modes[]={
    "Automatic - match cuts or render effects", "Render with effects",
    "Match cuts - low memory", "Fast cuts - different compression",
    "Parallel with effects - different compression", "Constant bitrate",
    "Reuse original H.264 - independent cuts only"
};
constexpr int modeCount=sizeof(modes)/sizeof(*modes);
static_assert(modeCount==int(Mode::Reuse)+1);
constexpr char rateName[]="BloodRateMbps";
constexpr char audioName[]="BloodAAC";
constexpr char soundName[]="BloodAdobeAudio";
constexpr char soundLabel[]="Match stereo AAC via Media Encoder 2027";
struct Problem {
    int code;
    std::string detail;
};
void check(prSuiteError err,const char *why){
    if(err) throw Problem{exportReturn_InternalError,why};
}
void log(const std::string& line){
    if(std::getenv("BLOOD_PLUGIN_TRACE")) std::fprintf(stderr,"[Blood/Pr] %s\n",line.c_str());
}
struct Source {
    int w=0,h=0,fields=0,parX=0,parY=0;
    PrTime time=0,ticks=0;
    PrAudioChannelType channels=kPrAudioChannelType_Stereo;
    bool valid() const {
        return w>=16 && w<=8192 && h>=16 && h<=8192 && !(w&1) && !(h&1) &&
            fields==prFieldsNone && parX>0 && parX==parY && time>0 && ticks>0;
    }
};
struct Instance {
    SPBasicSuite *basic;
    csSDK_uint32 id;
    Suite<PrSDKExportInfoSuite> info;
    Suite<PrSDKExportParamSuite> params;
    Suite<PrSDKTimeSuite> time;
    Instance(SPBasicSuite* b,csSDK_uint32 number):
        basic(b),id(number),info(b,kPrSDKExportInfoSuite,kPrSDKExportInfoSuiteVersion),
        params(b,kPrSDKExportParamSuite,kPrSDKExportParamSuiteVersion),time(b,kPrSDKTimeSuite,kPrSDKTimeSuiteVersion){}
    Source source() const{
        auto read=[&](PrExportSourceInfoSelector field) {
            PrParam value{};
            if(info->GetExportSourceInfo(id,field,&value))return PrParam{};
            return value;
        };
        Source s;
        s.w=read(kExportInfo_VideoWidth).mInt32;
        s.h=read(kExportInfo_VideoHeight).mInt32;
        s.time=read(kExportInfo_VideoFrameRate).mInt64;
        s.fields=read(kExportInfo_VideoFieldType).mInt32;
        s.parX=read(kExportInfo_PixelAspectNumerator).mInt32;
        s.parY=read(kExportInfo_PixelAspectDenominator).mInt32;
        auto a=read(kExportInfo_AudioChannelsType).mInt32;
        if(a) s.channels=PrAudioChannelType(a);
        check(time->GetTicksPerSecond(&s.ticks),"Missing time base.");
        return s;
    }
    void defaults() {
        csSDK_int32 group=0;
        check(params->AddMultiGroup(id,&group),"Cannot add settings.");
        auto tab=[&](const char* parent,const char* name,const char* label){
            prUTF16Char title[128]{};
            chars(title,label);
            check(params->AddParamGroup(id,group,parent,name,title,0,0,0),"Cannot create settings group.");
        };
        auto integer=[&](const char* parent,const char* name,const char* label,int low,int high,int value,bool slider=false){
            exNewParamInfo param{};
            chars(param.identifier,name);
            chars(param.name,label);
            param.paramType=exParamType_int;
            param.flags=slider?exParamFlag_slider:exParamFlag_none;
            param.paramValues.rangeMin.intValue=low;
            param.paramValues.rangeMax.intValue=high;
            param.paramValues.value.intValue=value;
            param.paramValues.disabled=(low==high);
            check(params->AddParam(id,group,parent,&param),"Cannot register settings.");
        };
        tab(ADBETopParamGroup,ADBEVideoTabGroup,"Video");
        tab(ADBEVideoTabGroup,ADBEVideoCodecGroup,"H.264 Main   /   Match sequence");
        integer(ADBEVideoCodecGroup,modeName,"Video mode",0,modeCount-1,int(Mode::Automatic));
        integer(ADBEVideoCodecGroup,rateName,"Target bitrate (Mbps)",1,250,source().w>=3000?76:15,true);
        tab(ADBETopParamGroup,ADBEAudioTabGroup,"Audio");
        tab(ADBEAudioTabGroup,ADBEAudioCodecGroup,"AAC   /   Match mono or stereo");
        integer(ADBEAudioCodecGroup,audioName,"Sample rate (Hz)",48000,48000,48000);
        exNewParamInfo setting{};
        chars(setting.identifier,soundName);chars(setting.name,soundLabel);
        setting.paramType=exParamType_bool;setting.paramValues.rangeMax.intValue=1;
        check(params->AddParam(id,group,ADBEAudioCodecGroup,&setting),"Cannot register the AAC option.");
    }
    void label(){
        prUTF16Char str[128]{};
        chars(str,"Target bitrate (Mbps)");
        check(params->SetParamName(id,0,rateName,str),"Cannot label the bitrate control.");
        chars(str,"Video mode");
        check(params->SetParamName(id,0,modeName,str),"Cannot label the video mode.");
        check(params->ClearConstrainedValues(id,0,modeName),"Cannot reset the video menu.");
        for(int i=0;i<modeCount;i++){
            exOneParamValueRec item{};item.intValue=i;
            chars(str,modes[i]);
            check(params->AddConstrainedValuePair(id,0,modeName,&item,str),"Cannot populate the video menu.");
        }
        chars(str,soundLabel);
        check(params->SetParamName(id,0,soundName,str),"Cannot label the Adobe audio setting.");
        chars(str,"Sample rate (Hz)");
        check(params->SetParamName(id,0,audioName,str),"Cannot label the sample rate.");
    }
    Mode mode()const{
        exParamValues data{};
        const char* why="Choose a video mode in Blood Render H.264.";
        if(params->GetParamValue(id,0,modeName,&data) || data.value.intValue<0 || data.value.intValue>=modeCount)
            throw Problem{exportReturn_ErrCodecBadInput,why};
        return Mode(data.value.intValue);
    }
    bool soundMatch()const{
        exParamValues value{};
        return !params->GetParamValue(id,0,soundName,&value) && value.value.intValue==1;
    }
    int rate() const {
        exParamValues data{};
        check(params->GetParamValue(id,0,rateName,&data),"Choose a new Blood Render H.264 preset.");
        if(data.value.intValue<1 || data.value.intValue>250) throw Problem{exportReturn_ErrCodecBadInput,"Choose 1 to 250 Mbps."};
        return data.value.intValue;
    }
    void settings(exQueryOutputSettingsRec& q) const{
        auto s=source();
        q.outVideoWidth=s.w; q.outVideoHeight=s.h;
        q.outVideoFrameRate=s.time;
        q.outVideoAspectNum=q.outVideoAspectDen=1;
        q.outVideoFieldType=prFieldsNone;
        q.outAudioSampleRate=48000;
        q.outAudioSampleType=kPrAudioSampleType_32BitFloat;
        q.outAudioChannelType=s.channels==kPrAudioChannelType_Mono?s.channels:kPrAudioChannelType_Stereo;
        int bps=rate();
        q.outBitratePerSecond=(q.inExportVideo?bps*1000:0)+(q.inExportAudio?(s.channels==kPrAudioChannelType_Mono?96:((soundMatch() || bps>=50)?320:192)):0);
        q.outUseMaximumRenderPrecision=0;
    }
    void describe(exParamSummaryRec& q) const {
        auto s=source();
        int target=rate();
        if(q.exportVideo){
            auto route=mode();
            chars(q.videoSummary,std::to_string(s.w)+"x"+std::to_string(s.h)+" progressive, H.264, Rec. 709");
            if(route==Mode::Reuse){
                chars(q.bitrateSummary,"Keep original video and bitrate. Rebuild audio from the sequence.");
            }else{
                chars(q.bitrateSummary,std::to_string(target)+" Mbps, "+modes[int(route)]);
            }
        }
        if(q.exportAudio){
            if(soundMatch()) chars(q.audioSummary,"Media Encoder 2027, AAC 320 kbps, stereo, 48 kHz");
            else chars(q.audioSummary,s.channels==kPrAudioChannelType_Mono?"AAC, mono, 48 kHz":"AAC, stereo, 48 kHz");
        }
    }
};
std::string location(const Instance& instance,csSDK_uint32 file){
    Suite<PrSDKExportFileSuite> path(instance.basic,kPrSDKExportFileSuite,kPrSDKExportFileSuiteVersion);
    csSDK_int32 size=0;
    check(path->GetPlatformPath(file,&size,nullptr),"Cannot query the output path.");
    if(size<=0 || size>65536) throw Problem{exportReturn_ErrOutputBuffer,"Invalid output path."};
    std::vector<prUTF16Char> raw(size+1);
    check(path->GetPlatformPath(file,&size,raw.data()),"Choose a local output file.");
    size_t length=std::find(raw.begin(),raw.end(),0)-raw.begin();
    NSString* name=[[NSString alloc] initWithCharacters:reinterpret_cast<unichar*>(raw.data()) length:length];
    if(!name.isAbsolutePath || !name.fileSystemRepresentation) throw Problem{exportReturn_ErrOutputBuffer,"Expected an absolute local path."};
    return name.fileSystemRepresentation;
}
struct Render {
    Instance& app;
    Suite<PrSDKSequenceRenderSuite> video;
    Suite<PrSDKPPixSuite> pixels;
    Suite<PrSDKExportProgressSuite> progress;
    std::unique_ptr<Suite<PrSDKSequenceAudioSuite1>> audio;
    csSDK_uint32 vid=0,aid=0;
    bool hasVideo=false,hasAudio=false,hasColor=false,hasLUT=false,mixActive=false;
    PrSDKColorSpaceID color{};
    PrSDKLUTID lut{};
    std::unique_ptr<Suite<PrSDKPPix2Suite>> planes;
    static constexpr auto yuv709=PrPixelFormat_YUV_420_MPEG2_FRAME_PICTURE_PLANAR_8u_709;
    blood::Movie writer;
    std::unique_ptr<blood::Fresh> rendered;
    int64_t supplied()const{return rendered?rendered->submitted():writer.plan().next_picture;}
    std::vector<float> a,b;
    explicit Render(Instance& i):app(i),
        video(i.basic,kPrSDKSequenceRenderSuite,kPrSDKSequenceRenderSuiteVersion),
        pixels(i.basic,kPrSDKPPixSuite,kPrSDKPPixSuiteVersion),
        progress(i.basic,kPrSDKExportProgressSuite,kPrSDKExportProgressSuiteVersion){}
    ~Render(){
        if(hasAudio) (*audio)->ReleaseAudioRenderer(app.id,aid);
        if(hasVideo) video->ReleaseVideoRenderer(app.id,vid);
    }
    void update(float fraction){
        auto err=progress->UpdateProgressPercent(app.id,fraction);
        if(err==suiteError_ExporterSuspended) err=progress->WaitForResume(app.id);
        if(err) throw Problem{exportReturn_Abort,"Cancelled."};
    }
    void mix(PrTime frameDuration){
        while(writer.plan().requested_samples){
            csSDK_int32 available=0;
            check((*audio)->GetMaxBlip(aid,frameDuration,&available),"Missing audio read limit.");
            if(available<=0) throw Problem{exportReturn_ErrInputBuffer,"No audio samples available."};
            size_t count=size_t(std::min<int64_t>({writer.plan().requested_samples,available,16384}));
            a.resize(count);b.resize(count);
            float* channel[2]={a.data(),b.data()};
            check((*audio)->GetAudio(aid,csSDK_uint32(count),channel,1),"Cannot read timeline audio.");
            // A complete but empty mix must not pass as a successful
            // export. Intentional silent jobs can turn off Export Audio.
            for(size_t i=0;i<count;i++){
                const float l=a[i],r=writer.plan().channels==2?b[i]:0.0f;
                if(!std::isfinite(l) || !std::isfinite(r))
                    throw Problem{exportReturn_ErrAudioEncoder,"Invalid samples in the timeline mix."};
                if(l!=0 || r!=0)mixActive=true;
            }
            if(!writer.audio(writer.plan().next_sample,count,a.data(),blood::PCM::PlanarFloat,b.data()))
                throw Problem{exportReturn_ErrAudioEncoder,writer.error()};
        }
    }
    static constexpr auto native420=PrPixelFormat_YUV_420_MPEG4_FRAME_PICTURE_BIPLANAR_8u_709;
    std::unique_ptr<Suite<PrSDKClipRenderSuite>> importer;
    csSDK_int32 clipID=0;
    void verify(blood::Compressed& original,int64_t index,const Source& s,const blood::Planar& rendered){
        if(!importer){
            if(!original.matches(index,rendered))throw Problem{exportReturn_ErrCodecBadInput,original.error()};
            return;
        }
        const char* why="Cannot verify the original H.264 image. Choose Render with effects.";
        if(index<0 || s.time<=0 || index>INT64_MAX/s.time || !(*importer)->FindFrame)throw Problem{exportReturn_ErrCodecBadInput,why};
        PrTime when=index*s.time;
        ClipFrameFormat requested{native420,s.w,s.h};
        PPixHand image=nullptr;
        auto rc=(*importer)->FindFrame(clipID,&when,&requested,1,true,&image);
        struct Frame{PPixHand h;const PrSDKPPixSuite* api;~Frame(){if(h)api->Dispose(h);}}owner{image,pixels.operator->()};
        if(rc || !image){
            log("Source decode status "+std::to_string(int(rc))+", got image "+std::to_string(!!image));
            throw Problem{exportReturn_ErrCodecBadInput,why};
        }
        prRect bounds{};PrPixelFormat fmt{};
        char *y=nullptr,*uv=nullptr,*v=nullptr;csSDK_uint32 dy=0,duv=0,dv=0;
        if(pixels->GetBounds(image,&bounds) || bounds.right-bounds.left!=s.w || bounds.bottom-bounds.top!=s.h ||
           pixels->GetPixelFormat(image,&fmt) || fmt!=native420 ||
           (*planes)->GetYUV420PlanarBuffers(image,PrPPixBufferAccess_ReadOnly,&y,&dy,&uv,&duv,&v,&dv) ||
           !y || !uv || v || dv || dy<unsigned(s.w) || duv<unsigned(s.w) || dy>1048576 || duv>1048576)
            throw Problem{exportReturn_ErrCodecBadInput,why};
        blood::NativePicture raw{reinterpret_cast<uint8_t*>(y),reinterpret_cast<uint8_t*>(uv),int32_t(dy),int32_t(duv)};
        if(!original.matches(index,rendered,&raw))throw Problem{exportReturn_ErrCodecBadInput,original.error()};
    }
    void frame(PrTime when,const Source& s,blood::Compressed* witness=nullptr,int64_t sourceTime=0){
        for(;;){
            try{readFrame(when,s,witness,sourceTime);return;}
            catch(const Problem& e){
                // Retry a declined planar request in the RGB path exactly once,
                // after the host releases the old frame and before advancing.
                if(witness || !planes || (e.code!=exportReturn_ErrInputBuffer && e.code!=exportReturn_ErrInvalidPixelFormat))throw;
                log("Host declined planar video. Retrying the same frame as BGRA.");
                planes.reset();
            }
        }
    }
    void readFrame(PrTime when,const Source& s,blood::Compressed* witness,int64_t sourceTime){
        // Ask for the same 4:2:0 sampling used by the hardware H.264
        // exporter. Importer-backed witnesses check that same output grid.
        const PrPixelFormat formats[]={native420,yuv709,PrPixelFormat_BGRA_4444_8u};
        int begin=!planes?2:(witness && !importer)?1:0;
        const auto format=formats[begin];
        auto init=[&](auto& request){
            request.inRequestedPixelFormatArray=formats+begin;
            // Multiple acceptable destinations can make a pull render pass
            // through 8-bit RGB before NV12. Request only the delivery format.
            // Non-witness renders can retry through the explicit BGRA branch.
            request.inRequestedPixelFormatArrayCount=1;
            request.inWidth=s.w;
            request.inHeight=s.h;
            request.inPixelAspectRatioNumerator=1;
            request.inPixelAspectRatioDenominator=1;
            request.inRenderQuality=kPrRenderQuality_High;
            request.inFieldType=prFieldsNone;
            request.inDeinterlaceQuality=kPrRenderQuality_High;
            request.inCompositeOnBlack=1;
        };
        SequenceRender_GetFrameReturnRec response{};
        prSuiteError rc;
        if(hasColor){
            // Every managed request retains the host color space and optional
            // output LUT, including on a planar-to-BGRA retry.
            if(video->RenderColorManagedVideoFrameAndConformToPixelFormat2 || video->RenderColorManagedVideoFrame2){
                SequenceRender_ParamsRecExt2 request{};
                init(request);
                request.inPrSDKColorSpaceID=color;
                request.inPrSDKLUTID=lut;
                rc=video->RenderColorManagedVideoFrameAndConformToPixelFormat2 ?
                    video->RenderColorManagedVideoFrameAndConformToPixelFormat2(vid,when,&request,kRenderCacheType_None,format,&response) :
                    video->RenderColorManagedVideoFrame2(vid,when,&request,kRenderCacheType_None,&response);
            }else if(!hasLUT && (video->RenderColorManagedVideoFrameAndConformToPixelFormat || video->RenderColorManagedVideoFrame)){
                SequenceRender_ParamsRecExt request{};
                init(request);
                request.inPrSDKColorSpaceID=color;
                rc=video->RenderColorManagedVideoFrameAndConformToPixelFormat ?
                    video->RenderColorManagedVideoFrameAndConformToPixelFormat(vid,when,&request,kRenderCacheType_None,format,&response) :
                    video->RenderColorManagedVideoFrame(vid,when,&request,kRenderCacheType_None,&response);
            }else throw Problem{exportReturn_ErrColorSpace,"The host cannot render the requested export color settings."};
        }else{
            SequenceRender_ParamsRec request{};
            init(request);
            if(!video->RenderVideoFrameAndConformToPixelFormat && !video->RenderVideoFrame)
                throw Problem{exportReturn_ErrInputBuffer,"The host has no compatible frame renderer."};
            rc=video->RenderVideoFrameAndConformToPixelFormat ?
                video->RenderVideoFrameAndConformToPixelFormat(vid,when,&request,kRenderCacheType_None,format,&response) :
                video->RenderVideoFrame(vid,when,&request,kRenderCacheType_None,&response);
        }
        struct Frame {
            PPixHand handle;
            const PrSDKPPixSuite* suite;
            ~Frame(){ if(handle) suite->Dispose(handle); }
        } release{response.outFrame,pixels.operator->()};
        if(rc==exportReturn_Abort || response.returnVal==exportReturn_Abort) throw Problem{exportReturn_Abort,"Cancelled."};
        if(rc || response.returnVal || !response.outFrame) throw Problem{exportReturn_ErrInputBuffer,"Premiere could not supply a timeline frame."};
        // A repeat count on a finished host render can be used directly.
        // Never infer holds from the source clip or its frame rate.
        int64_t repeats=witness?1:be_stream_hold(response.repeatCount,writer.plan().frames-supplied());
        if(!witness && (benc_last_trap_code() || repeats<1))throw Problem{exportReturn_ErrInputBuffer,"Invalid repeated frame interval."};
        submit(response.outFrame,s,repeats,witness,sourceTime);
    }
    // A pushed PPix belongs to Premiere. The synchronous reader owns a separate
    // release guard. Neither path lets the host pointer escape this call.
    void submit(PPixHand handle,const Source& s,int64_t repeats,blood::Compressed* witness=nullptr,int64_t sourceTime=0){
        const auto format=planes?((witness && !importer)?yuv709:native420):PrPixelFormat_BGRA_4444_8u;
        char* data=nullptr;
        csSDK_int32 stride=0;
        PrPixelFormat actual{};
        prRect bounds{};
        check(pixels->GetPixelFormat(handle,&actual),"Missing pixel format.");
        check(pixels->GetBounds(handle,&bounds),"Missing pixel bounds.");
        if(bounds.right-bounds.left!=s.w || bounds.bottom-bounds.top!=s.h)
            throw Problem{exportReturn_ErrInvalidPixelFormat,"Unexpected frame size."};
        if(planes && (actual==yuv709 || ((!witness || importer) && actual==native420))){
            const bool nv12=actual==native420;
            char *y=nullptr,*u=nullptr,*v=nullptr;
            csSDK_uint32 dy=0,du=0,dv=0;
            if(!(*planes)->GetYUV420PlanarBuffers ||
                (*planes)->GetYUV420PlanarBuffers(handle,PrPPixBufferAccess_ReadOnly,&y,&dy,&u,&du,&v,&dv) ||
                !y || !u || (nv12 ? (v || dv || !be_stream_valid_nv12(s.w,int32_t(dy),int32_t(du))) :
                            (!v || !be_stream_valid420(s.w,int32_t(dy),int32_t(du),int32_t(dv)))) || benc_last_trap_code())
                throw Problem{exportReturn_ErrInvalidPixelFormat,"Cannot map YUV planes."};
            if(supplied()==0)
                log(std::string(nv12?"NV12 709 pitches ":"Planar 709 pitches ")+std::to_string(int32_t(dy))+", "+std::to_string(int32_t(du))+", "+std::to_string(int32_t(dv)));
            blood::Planar image{reinterpret_cast<uint8_t*>(y),reinterpret_cast<uint8_t*>(u),reinterpret_cast<uint8_t*>(v),int32_t(dy),int32_t(du),int32_t(dv),nv12};
            if(witness){
                verify(*witness,sourceTime,s,image);
                return;
            }
            if(rendered){
                if(!rendered->submit(writer,&image,nullptr,0,blood::Layout::BGRA,repeats))
                    throw Problem{exportReturn_ErrVideoEncoder,rendered->error()};
                return;
            }
            if(!writer.frame420(supplied(),image,repeats))throw Problem{exportReturn_ErrVideoEncoder,writer.error()};
            return;
        }
        if(witness)throw Problem{exportReturn_ErrInvalidPixelFormat,"Cannot check source pixels. Choose Render with effects."};
        if(actual!=PrPixelFormat_BGRA_4444_8u)throw Problem{exportReturn_ErrInvalidPixelFormat,"Need BGRA or planar Rec. 709."};
        check(pixels->GetRowBytes(handle,&stride),"Missing row stride.");
        int64_t pitch=std::abs(int64_t(stride));
        bool valid=actual==PrPixelFormat_BGRA_4444_8u &&
            pitch>=s.w*4 && pitch<=1048576;
        if(!valid || supplied()==0){
            log("Frame format "+std::to_string(actual)+" vs "+std::to_string(format)+", "+
                std::to_string(bounds.right-bounds.left)+"x"+std::to_string(bounds.bottom-bounds.top)+
                ", signed stride "+std::to_string(stride)+", expected "+std::to_string(s.w)+"x"+std::to_string(s.h));
        }
        if(!valid) throw Problem{exportReturn_ErrInvalidPixelFormat,"Expected a full-resolution BGRA frame."};
        check(pixels->GetPixels(handle,PrPPixBufferAccess_ReadOnly,&data),"Cannot read frame.");
        if(!data) throw Problem{exportReturn_ErrInputBuffer,"No address for the supplied frame."};
        auto layout=blood::Layout::InvertedBGRA;
        if(stride<0){
            data+=int64_t(stride)*(s.h-1);
            layout=blood::Layout::BGRA;
        }
        if(rendered){
            if(!rendered->submit(writer,nullptr,data,pitch,layout,repeats))
                throw Problem{exportReturn_ErrVideoEncoder,rendered->error()};
            return;
        }
        if(!writer.frame(supplied(),repeats,data,pitch,pitch*s.h,layout))
            throw Problem{exportReturn_ErrVideoEncoder,writer.error()};
    }
    struct Loop {
        Render& owner;
        const Source& src;
        const PrSDKExporterUtilitySuite* api;
        std::mutex lock;
        Problem problem{0,{}};
        bool bad=false;
        Loop(Render& r,const Source& s,const PrSDKExporterUtilitySuite* a):owner(r),src(s),api(a){}
        void deliver(csSDK_uint32 pass,csSDK_uint32 index,csSDK_uint32 count,PPixHand image){
            const auto& p=owner.writer.plan();
            const auto before=owner.supplied();
            if(before<4 || before%900==0)log("Pushed pass "+std::to_string(pass)+", index "+std::to_string(index)+", repeat "+std::to_string(count)+", planned "+std::to_string(before));
            int64_t left=std::max<int64_t>(1,count);
            if(!image || index!=before || pass>1 || left>p.frames-before)
                throw Problem{exportReturn_ErrInputBuffer,"Host supplied a missing, out-of-order or out-of-range frame."};
            while(left){
                auto n=be_stream_hold(left,p.frames-owner.supplied());
                if(benc_last_trap_code() || n<1 || n>left)throw Problem{exportReturn_ErrInputBuffer,"Invalid hold in host export loop."};
                @autoreleasepool{
                    owner.submit(image,src,n);
                    if(owner.hasAudio)owner.mix(src.time);
                }
                left-=n;
                if(left && api->ReportIntermediateProgressForRepeatedVideoFrame &&
                   api->ReportIntermediateProgressForRepeatedVideoFrame(owner.app.id,csSDK_uint32(n)))
                    throw Problem{exportReturn_Abort,"Cancelled."};
            }
        }
        static prSuiteError push(csSDK_uint32 pass,csSDK_uint32 index,csSDK_uint32 count,PPixHand image,void* user) noexcept {
            if(!user)return exportReturn_InternalError;
            auto& self=*static_cast<Loop*>(user);
            @autoreleasepool{
                @try{
                    try{
                        std::lock_guard<std::mutex> guard(self.lock);
                        if(self.bad)return exportReturn_InternalError;
                        try{self.deliver(pass,index,count,image);return 0;}
                        catch(Problem& e){
                            self.bad=true;self.problem=std::move(e);
                            return self.problem.code;
                        }
                    }catch(...){return exportReturn_InternalError;}
                }@catch(NSException*){return exportReturn_InternalError;}
            }
        }
    };
    bool runLoop(const Source& src,PrTime start,PrTime end){
        if(hasLUT || !planes || std::getenv("BLOOD_FORCE_PULL"))return false;
        try{
            Suite<PrSDKExporterUtilitySuite> suite(app.basic,kPrSDKExporterUtilitySuite,kPrSDKExporterUtilitySuiteVersion);
            if(!suite->DoMultiPassExportLoop)return false;
            Loop loop(*this,src,suite.operator->());
            ExportLoopRenderParams r{};
            r.inRenderParamsSize=sizeof(r);
            r.inRenderParamsVersion=1;
            r.inFinalPixelFormat=native420;
            r.inStartTime=start;
            r.inEndTime=end;
            r.inReservedProgressPostRender=.002f;
            log("Requesting host export loop.");
            auto rc=suite->DoMultiPassExportLoop(app.id,&r,1,Loop::push,&loop);
            log("Host loop returned "+std::to_string(rc)+" after "+std::to_string(supplied())+" frames.");
            if(loop.bad)throw loop.problem;
            if(rc==exportReturn_Abort)throw Problem{exportReturn_Abort,"Cancelled."};
            if(rc || supplied()!=writer.plan().frames)
                throw Problem{exportReturn_ErrInputBuffer,"Premiere could not finish the host export loop."};
            return true;
        }catch(const blood::MissingSuite&){return false;}
    }
    void makeRenderer(const Source& s){
        check(video->MakeVideoRenderer(app.id,&vid,s.time),"Cannot create video renderer.");
        hasVideo=true;
    }
    template<class Job> void run(const Job& work,PrSDKLUTID exportLut=kPrSDKLUTID_Invalid){
        color=work.exportColorSpaceID;
        lut=exportLut;
        hasColor=std::memcmp(&color,&kPrSDKColorSpaceID_Invalid,sizeof(color))!=0;
        hasLUT=std::memcmp(&lut,&kPrSDKLUTID_Invalid,sizeof(lut))!=0;
        if(hasLUT && !hasColor) throw Problem{exportReturn_ErrColorSpace,"The host did not supply a color space for this export LUT."};
        if(!work.exportVideo || work.endTime<=work.startTime || work.startTime<0)
            throw Problem{exportReturn_ErrCodecBadInput,"Select a non-empty video range."};
        const auto s=app.source();
        if(!s.valid()) throw Problem{exportReturn_ErrCodecBadInput,"Use a progressive, square-pixel SDR sequence with even dimensions."};
        if(work.embedCaptions) throw Problem{exportReturn_ErrCodecBadInput,"Embedded captions are unsupported."};
        if(work.exportAudio && s.channels!=kPrAudioChannelType_Mono && s.channels!=kPrAudioChannelType_Stereo)
            throw Problem{exportReturn_IncompatibleAudioChannelType,"Choose a mono or stereo mix."};
        const auto common=std::gcd(s.time,s.ticks);
        blood::Plan p{};
        p.width=s.w; p.height=s.h; p.fps=s.ticks/common; p.scale=s.time/common;
        if((work.endTime-work.startTime)%s.time)
            throw Problem{exportReturn_ErrCodecBadInput,"Select a whole number of video frames."};
        p.frames=(work.endTime-work.startTime)/s.time;
        p.channels=work.exportAudio ? (s.channels==kPrAudioChannelType_Mono?1:2) : 0;
        p.sample_rate=p.channels ? 48000 : 0;
        p.mbps=app.rate();
        log("Start "+std::to_string(p.frames)+" frames, "+std::to_string(p.channels)+" channels.");
        update(0);
        const Mode mode=app.mode();
        const bool automatic=mode==Mode::Automatic,copy=mode==Mode::Reuse;
        bool match=mode==Mode::Match,direct=mode==Mode::Fast||match,sourceBased=direct||copy;
        const bool parallel=mode==Mode::Parallel,constant=mode==Mode::Constant;
        if(sourceBased && hasLUT)throw Problem{exportReturn_ErrColorSpace,"Choose Render with effects to include the output LUT."};
        blood::Segments segments;
        std::map<std::string,std::unique_ptr<blood::Compressed>> originals;
        if(!std::getenv("BLOOD_FORCE_RGB")){
            try { planes=std::make_unique<Suite<PrSDKPPix2Suite>>(app.basic,kPrSDKPPix2Suite,kPrSDKPPix2SuiteVersion); }
            catch(const blood::MissingSuite&) { log("Using BGRA."); }
        }
        auto name=location(app,work.fileObject);
        std::unique_ptr<blood::Fresh> worker;
        const bool attempt=automatic && !hasLUT && work.startTime==0 && planes;
        if(attempt)sourceBased=direct=match=true;
        // Automatic can select a full host render only during inspection,
        // before creating any movie or reading the mix. Never hide cancellation,
        // a decoder mismatch, or a failed frame behind a second render.
        auto hostOnly=[&]{
            match=direct=sourceBased=false;
            worker.reset();importer.reset();originals.clear();
            log("Using the full Premiere render path.");
        };
        if(sourceBased)try{
            if(!planes)throw Problem{exportReturn_ErrInvalidPixelFormat,"Cannot check pixels. Choose Render with effects."};
            if(!segments.inspect(app.basic,work.timelineData,s.time,yuv709,work.exportColorSpaceID,work.startTime,work.endTime,s.w,s.h) ||
               !segments.covers(work.startTime,work.endTime,s.time,direct) || (automatic && !segments.nativeClip))
                throw Problem{exportReturn_ErrCodecBadInput,"This sequence needs rendering. Choose Automatic or Render with effects."};
            if(segments.nativeClip){
                importer=std::make_unique<Suite<PrSDKClipRenderSuite>>(app.basic,kPrSDKClipRenderSuite,kPrSDKClipRenderSuiteVersion);
            }
            std::vector<std::string> chain;
            for(const auto& span:segments.spans){
                if(!originals.count(span.file)){
                    if(originals.size()>=32)throw Problem{exportReturn_ErrCodecBadInput,"Use Render for more than 32 input files."};
                    auto source=std::make_unique<blood::Compressed>();
                    if(!source->open(span.file,p,direct))throw Problem{exportReturn_ErrCodecBadInput,source->error()};
                    originals.emplace(span.file,std::move(source));
                }
                if(chain.empty() || chain[chain.size()-2]!=span.file){
                    chain.push_back(span.file);
                    chain.emplace_back();
                }
                auto& ranges=chain.back();
                if(!ranges.empty())ranges+=",";
                ranges+=std::to_string(span.sourceIn/s.time)+":"+std::to_string(span.sourceOut/s.time);
            }
            if(automatic && (!be_stream_can_match(work.startTime,segments.nativeClip,segments.spans.size(),originals.size(),hasLUT) ||
                            benc_last_trap_code()))
                throw Problem{exportReturn_ErrCodecBadInput,"The automatic path requires verified source clips."};
            if(direct){
                auto firstRanges=chain[1];
                if(chain.size()==2)chain.clear();
                worker=std::make_unique<blood::Fresh>();
                if(!worker->start(segments.spans.front().file,firstRanges,p,[this,p]{
                    update(float(supplied())/float(p.frames+1));
                },match,chain))throw Problem{exportReturn_ErrVideoEncoderCreation,worker->error()};
            }
        }catch(const Problem& e){
            if(!attempt || (e.code!=exportReturn_ErrCodecBadInput && e.code!=exportReturn_ErrVideoEncoderCreation &&
                e.code!=exportReturn_ErrInvalidPixelFormat))throw;
            hostOnly();
        }catch(const blood::MissingSuite&){
            if(!attempt)throw;
            hostOnly();
        }
        if(automatic && std::getenv("BLOOD_RENDER_SESSION"))
            std::fprintf(stderr,"[Blood Render] selected=%s\n",match?"match":"render");
        if(parallel){
            rendered=std::make_unique<blood::Fresh>();
            if(!rendered->startFrames(p))throw Problem{exportReturn_ErrVideoEncoderCreation,rendered->error()};
            log("Rendering through Premiere and encoding in parallel.");
        }
        auto format=parallel?rendered->format():direct?worker->format():(copy?originals.begin()->second->format():nullptr);
        // A rendered VBR export keeps the full host effect and LUT stack.
        // The host supplies final 709 planes, or RGB on its fallback path.
        // Source-based options carry already compressed video.
        writer.reserveForHost(work.reserveMetaDataSpace);
        if(!writer.start(name,p,format,!sourceBased && constant,!sourceBased && !parallel && !constant,app.soundMatch()?320:0)) throw Problem{exportReturn_ErrVideoEncoderCreation,writer.error()};
        if(p.channels){
            audio=std::make_unique<Suite<PrSDKSequenceAudioSuite1>>(app.basic,kPrSDKSequenceAudioSuite,kPrSDKSequenceAudioSuiteVersion1);
            check((*audio)->MakeAudioRenderer(app.id,work.startTime,s.channels,kPrAudioSampleType_32BitFloat,48000,&aid),"Cannot read the mix.");
            hasAudio=true;
        }
        if(sourceBased){
            makeRenderer(s);
            int64_t sourceEnd=-1;
            const blood::Compressed *last=nullptr;
            for(const auto& span:segments.spans){
                auto& original=*originals.at(span.file);
                clipID=span.nativeClip;
                const int64_t first=span.sourceIn/s.time,n=(span.sourceOut-span.sourceIn)/s.time;
                // Let Premiere prove the cuts eligible, then compare both edges
                // and the midpoint to catch stale proxies and ambiguous offsets.
                int64_t previous=-1;
                for(int64_t rel:std::array<int64_t,3>{0,n/2,n-1}){
                    if(rel==previous)continue;
                    previous=rel;
                    @autoreleasepool{
                        update(float(supplied())/float(p.frames+1));
                        frame(span.sequenceIn+rel*s.time,s,&original,first+rel);
                    }
                }
                // Blood coalesces adjacent span boundaries with continuous
                // source time. The timeline still gets all witness checks.
                const bool jump=last!=&original || sourceEnd!=first;
                last=&original;
                sourceEnd=first+n;
                if(copy && !original.begin(first,n))throw Problem{exportReturn_ErrCodecBadInput,original.error()};
                for(int64_t i=0;i<n;i++){
                    @autoreleasepool{
                        if(direct){
                            if(!worker->next(writer,i==0 && jump))throw Problem{exportReturn_ErrVideoEncoder,worker->error()};
                        }else if(!original.next(writer))throw Problem{exportReturn_ErrCodecBadInput,original.error()};
                        if(hasAudio)mix(s.time);
                        if(i%16==0 || i+1==n)update(float(supplied())/float(p.frames+1));
                    }
                }
            }
            if(direct && !worker->finish())throw Problem{exportReturn_ErrVideoEncoder,worker->error()};
            for(const auto& x:originals)if(!x.second->unchanged())throw Problem{exportReturn_ErrCodecBadInput,"Source movie changed during export."};
            log(match?"Matched Premiere video. Used the timeline mix.":direct?"Fresh H.264 from source. Used the timeline mix.":"Source pictures copied. Used the timeline mix.");
        }else if(!runLoop(s,work.startTime,work.endTime)){
            makeRenderer(s);
            while(supplied()<p.frames){
                int64_t i=supplied();
                @autoreleasepool{
                    frame(work.startTime+i*s.time,s);
                    if(hasAudio) mix(s.time);
                    const int64_t done=supplied();
                    if(done<=i || done>p.frames)throw Problem{exportReturn_ErrVideoEncoder,"Video did not advance."};
                    if(i==0 || done/900>i/900) log("Encoded "+std::to_string(done)+" frames.");
                    update(float(done)/float(p.frames+1));
                }
            }
        }
        if(rendered){
            if(!rendered->drain(writer))throw Problem{exportReturn_ErrVideoEncoder,rendered->error()};
            if(hasAudio)mix(s.time);
            log("Encoded all rendered frames. Used the timeline mix.");
        }
        if(hasAudio && !mixActive)
            throw Problem{exportReturn_ErrAudioEncoder,"Premiere returned silence. Check the mix or disable Export Audio."};
        if(!writer.finish()) throw Problem{exportReturn_ErrMuxer,writer.error()};
        // Commit succeeded. A late cancellation must not report a missing file.
        progress->UpdateProgressPercent(app.id,1.0f);
        log("Finished.");
    }
};
int announce(exExporterInfoRec& record){
    record.fileType=kind;
    record.classID=extensionID;
    chars(record.fileTypeName,"Blood Render H.264");
    chars(record.fileTypeDefaultExtension,"mp4");
    record.exportReqIndex=0;
    record.wantsNoProgressBar=record.hideInUI=record.singleFrameOnly=0;
    record.canExportAudio=record.canExportVideo=1;
    record.canConformToMatchParams=0;
    record.canEmbedCaptions=record.canEmbedColorProfile=0;
    record.supportsColorManagement=1;
    record.doesNotSupportAudioOnly=1;
    record.interfaceVersion=EXPORTMOD_VERSION;
    return exportReturn_ErrNone;
}
template<class R> Instance& instance(void* data) {
    void* context=static_cast<R*>(data)->privateData;
    if(!context) throw Problem{exportReturn_InternalError,"Missing exporter instance."};
    return *static_cast<Instance*>(context);
}
int dispatch(int selector,SPBasicSuite* basic,void* data){
    if(selector==exSelShutdown) return exportReturn_ErrNone;
    if(!data) return exportReturn_Unsupported;
    switch(selector){
        case exSelStartup:return announce(*static_cast<exExporterInfoRec*>(data));
        case exSelBeginInstance:{
            auto& task=*static_cast<exExporterInstanceRec*>(data);
            task.privateData=new Instance(basic,task.exporterPluginID);
            break;
        }
        case exSelEndInstance:{
            auto& task=*static_cast<exExporterInstanceRec*>(data);
            delete static_cast<Instance*>(task.privateData);task.privateData=nullptr;
            break;
        }
        case exSelGenerateDefaultParams:instance<exGenerateDefaultParamRec>(data).defaults(); break;
        case exSelPostProcessParams:instance<exPostProcessParamsRec>(data).label(); break;
        case exSelGetParamSummary:instance<exParamSummaryRec>(data).describe(*static_cast<exParamSummaryRec*>(data));break;
        case exSelQueryExportColorSpace:{
            auto& dst=static_cast<exQueryExportColorSpaceRec*>(data)->outExportColorSpace;
            dst.outColorSpaceType=kPrSDKColorSpaceType_SEITags;
            dst.outSEICodesRec=prSEIColorCodesRec(1,1,1,8,false,false,false);
            break;
        }
        case exSelQueryExportFileExtension:chars(static_cast<exQueryExportFileExtensionRec*>(data)->outFileExtension,"mp4");break;
        case exSelQueryOutputSettings:instance<exQueryOutputSettingsRec>(data).settings(*static_cast<exQueryOutputSettingsRec*>(data));break;
        case exSelValidateParamChanged:case exSelValidateOutputSettings:break;
        case exSelExport: Render(instance<exDoExportRec>(data)).run(*static_cast<exDoExportRec*>(data)); break;
        case exSelExport2:{
            auto& job=*static_cast<exDoExportRec2*>(data);
            Render(instance<exDoExportRec2>(data)).run(job,job.exportLUTID);
            break;
        }
        default:return exportReturn_Unsupported;
    }
    return exportReturn_ErrNone;
}
int report(SPBasicSuite* basic,const Problem& e,void* data,bool rendering){
    log(e.detail);
    if(rendering && data && e.code!=exportReturn_Abort){
        // Give only the app's private encoder process the same diagnostic
        // as the host. Do not log media paths from the project.
        if(std::getenv("BLOOD_RENDER_SESSION") && !e.detail.empty() && e.detail.size()<=384 &&
           e.detail.find_first_of("\r\n/\\")==std::string::npos)
            std::fprintf(stderr,"[Blood Render] problem=%s\n",e.detail.c_str());
        try{
            Suite<PrSDKErrorSuite1> err(basic,kPrSDKErrorSuite,kPrSDKErrorSuiteVersion1);
            csSDK_uint32 id;
            memcpy(&id,data,sizeof(id));
            err->SetErrorString(e.detail.c_str(),id);
        } catch(...) {}
        try{
            Suite<PrSDKExporterUtilitySuite> api(basic,kPrSDKExporterUtilitySuite,kPrSDKExporterUtilitySuiteVersion);
            if(api->ReportEvent){
                csSDK_uint32 id;memcpy(&id,data,sizeof(id));
                prUTF16Char title[64]{},desc[512]{};
                chars(title,"Blood Render H.264");chars(desc,e.detail);
                api->ReportEvent(id,PrSDKErrorSuite::kEventTypeError,title,desc);
            }
        }catch(...){}
    }
    return e.code;
}
}

extern "C" __attribute__((visibility("default"))) PREMPLUGENTRY xSDKExport(csSDK_int32 selector,exportStdParms* std,void* data,void*) {
    @autoreleasepool {
        SPBasicSuite* basic=nullptr;
        @try {
            try {
                const bool rendering=(selector==exSelExport || selector==exSelExport2);
                if(std && std->getSPBasicSuite)basic=std->getSPBasicSuite();
                log("Selector "+std::to_string(selector));
                try { return dispatch(selector,basic,data); }
                catch(const Problem& e) {return report(basic,e,data,rendering);}
                catch(const blood::MissingSuite& e) {return report(basic,{exportReturn_InternalError,std::string("Unavailable host service: ")+e.name},data,rendering);}
            } catch(...) {return exportReturn_InternalError;}
        } @catch(NSException* e){ return exportReturn_InternalError; }
    }
}
static_assert(std::is_same<decltype(&xSDKExport),ExportEntryFunc>::value,"Unexpected Premiere entry ABI");
