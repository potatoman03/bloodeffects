// Host ABI exerciser. This is a local test double, not Adobe Premiere.
#import <Foundation/Foundation.h>
#include <PrSDKExport.h>
#include <PrSDKExportParamSuite.h>
#include <PrSDKExportInfoSuite.h>
#include <PrSDKExportFileSuite.h>
#include <PrSDKExportProgressSuite.h>
#include <PrSDKErrorSuite.h>
#include <PrSDKExporterUtilitySuite.h>
#include <PrSDKSequenceRenderSuite.h>
#include <PrSDKSequenceAudioSuite.h>
#include <PrSDKPPixSuite.h>
#include <PrSDKPPix2Suite.h>
#include <PrSDKSmartRenderingSuite.h>
#include <PrSDKColorManagementSuite.h>
#include <PrSDKClipRenderSuite.h>
#include <PrSDKVideoSegmentSuite.h>
#include <PrSDKStringSuite.h>
#include <fstream>
#include <cmath>
#include <dlfcn.h>
#include <cassert>
#include <cstring>
#include <vector>
#include <map>
#include <iostream>
#include <string>
#include <sys/stat.h>

namespace {
constexpr PrTime second=254016000000LL;
PrTime shift=second*17;
int w=640,h=360;
PrTime step=second/30;
bool negative=false,missing=false,abortJob=false,paused=false,wrongSize=false;
int fields=0,liveSuites=0,video=0,audio=0,delivered=0,disposed=0,pulled=0;
float progressFraction=0;
std::vector<uint8_t> rgb;
std::vector<prUTF16Char> output;
std::string failure;
std::map<std::string,exParamValues> values;
SPBasicSuite basic{};
PrSDKExportParamSuite params{};
PrSDKExportInfoSuite info{};
PrSDKTimeSuite ticks{};
PrSDKSequenceAudioSuite1 seqA{};
PrSDKSequenceRenderSuite seqV{};
PrSDKPPixSuite ppix{};
PrSDKPPix2Suite planes{};
bool graphCase=false;
int entries=0,invalidMix=0;
enum TestMode { Automatic, Render, Match, Fast, Parallel, Constant, Reuse };
bool planar=false,decline=false,copy=false,bi=false;
constexpr auto nv12=PrPixelFormat_YUV_420_MPEG4_FRAME_PICTURE_BIPLANAR_8u_709;
int denial=0,acquired=0;
constexpr PrPixelFormat i420=PrPixelFormat_YUV_420_MPEG2_FRAME_PICTURE_PLANAR_8u_709;
int hold=0,managedCalls=0,oldManagedCalls=0;
bool managed=false,outputLUT=false;
const PrSDKColorSpaceID colorToken={{1234,5678}};
const PrSDKLUTID lutToken={{768,345}};
extern bool push;
int block(){return std::min(push?10000:4,std::max(1,hold));}
template<class T> int manage(csSDK_uint32 id,PrTime t,T* req,PrRenderCacheType cache,PrPixelFormat format,SequenceRender_GetFrameReturnRec* out){
    assert(managed && !memcmp(&req->inPrSDKColorSpaceID,&colorToken,sizeof(colorToken)));
    assert(format==(planar?((copy && !graphCase)?i420:nv12):PrPixelFormat_BGRA_4444_8u));
    SequenceRender_ParamsRec simple{};
    static_assert(offsetof(T,inPrSDKColorSpaceID)==sizeof(simple));
    std::memcpy(&simple,req,sizeof(simple));
    return seqV.RenderVideoFrame(id,t,&simple,cache,out);
}
bool benchmark=false;
int freshOffset=0;
constexpr int order[]={1,0,3,2,4};
PrSDKSmartRenderingSuite smart{};
PrSDKVideoSegmentSuite segments{};
PrSDKStringSuite strings{};
std::string source;
std::ifstream images;
std::vector<uint8_t> yPlane,cbPlane,crPlane;
PrSDKExportProgressSuite progress{};
PrSDKExportFileSuite files{};
PrSDKErrorSuite1 errors{};
PrSDKExporterUtilitySuite utility{};
bool push=false;
int badPush=0,events=0,repeatUpdates=0;
#include "GraphHost.hpp"
int stride(){return 4*w+32;}
static SPErr acquire(const char* name,int v,const void** out) {
    *out=nullptr;
    auto provide=[&](const char* key,int ver,const void* table){ if(!strcmp(name,key) && v==ver) *out=table; };
    provide(kPrSDKExportInfoSuite,kPrSDKExportInfoSuiteVersion,&info);
    provide(kPrSDKExportParamSuite,kPrSDKExportParamSuiteVersion,&params);
    provide(kPrSDKTimeSuite,kPrSDKTimeSuiteVersion,&ticks);
    provide(kPrSDKSequenceAudioSuite,kPrSDKSequenceAudioSuiteVersion1,&seqA);
    provide(kPrSDKSequenceRenderSuite,kPrSDKSequenceRenderSuiteVersion,&seqV);
    if(graphCase)provide(kPrSDKClipRenderSuite,kPrSDKClipRenderSuiteVersion,&clipHost);
    if(graphCase)provide(kPrSDKColorManagementSuite,kPrSDKColorManagementSuiteVersion,&graphColors);
    if(copy){
        provide(kPrSDKSmartRenderingSuite,kPrSDKSmartRenderingSuiteVersion,&smart);
        provide(kPrSDKVideoSegmentSuite,kPrSDKVideoSegmentSuiteVersion,&segments);
        provide(kPrSDKStringSuite,kPrSDKStringSuiteVersion,&strings);
    }
    if(push)provide(kPrSDKExporterUtilitySuite,kPrSDKExporterUtilitySuiteVersion,&utility);
    if(planar)provide(kPrSDKPPix2Suite,kPrSDKPPix2SuiteVersion,&planes);
    if(!missing)provide(kPrSDKPPixSuite,kPrSDKPPixSuiteVersion,&ppix);
    provide(kPrSDKExportProgressSuite,kPrSDKExportProgressSuiteVersion,&progress);
    provide(kPrSDKExportFileSuite,kPrSDKExportFileSuiteVersion,&files);
    provide(kPrSDKErrorSuite,kPrSDKErrorSuiteVersion1,&errors);
    if(!*out)return 1;
    liveSuites++;return 0;
}
void setup(){
    basic.AcquireSuite=acquire;
    utility.ReportEvent=[](csSDK_uint32 id,csSDK_uint32 kind,const prUTF16Char* title,const prUTF16Char* detail){
        assert(id==19 && kind==PrSDKErrorSuite::kEventTypeError && *title && *detail);events++;return 0;
    };
    utility.ReportIntermediateProgressForRepeatedVideoFrame=[](csSDK_uint32 id,csSDK_uint32 n){
        assert(id==19 && n==4);repeatUpdates++;
        return int(badPush==6?exportReturn_Abort:0);
    };
    utility.DoMultiPassExportLoop=[](csSDK_uint32 id,const ExportLoopRenderParams* req,csSDK_uint32 passes,PrSDKMultipassExportLoopFrameCompletionFunction callback,void* arg){
        assert(id==19 && passes==1 && !video && audio && req && req->inFinalPixelFormat==nv12);
        assert(req->inStartTime==shift && (req->inEndTime-shift)%step==0 && !req->inHardwareResidentFrameOutputSupported);
        assert(req->inRenderParamsSize==sizeof(ExportLoopRenderParams));
        int total=(req->inEndTime-shift)/step;
        for(int frame=0;frame<total;frame+=block()){
            if(frame>0 && badPush==4)break;
            if(frame>0 && badPush==5)return int(exportReturn_Abort);
            SequenceRender_ParamsRec item{};SequenceRender_GetFrameReturnRec out{};
            item.inWidth=w;item.inHeight=h;item.inRequestedPixelFormatArray=&nv12;item.inCompositeOnBlack=true;
            assert(!seqV.RenderVideoFrame(101,shift+step*frame,&item,kRenderCacheType_None,&out));
            int repeats=badPush==3?total+1:std::min(block(),total-frame);
            int rc=callback(0,frame+(badPush==2),hold?repeats:0,badPush==1?nullptr:out.outFrame,arg);
            assert(delivered==disposed+1); // The host owns this borrowed PPix.
            ppix.Dispose(out.outFrame);
            if(rc)return rc;
        }
        return 0;
    };
    segments.AcquireVideoSegmentsID=[](PrTimelineID,csSDK_int32* id){*id=15;acquired++;return 0;};
    segments.ReleaseVideoSegmentsID=[](csSDK_int32 id){assert(id==15&&acquired==1);acquired--;return 0;};
    strings.CopyToUTF8String=[](const PrSDKString*,prUTF8Char* dest,csSDK_uint32* n){
        assert(source.size()+1<*n);memcpy(dest,source.c_str(),source.size()+1);*n=source.size()+1;return 0;
    };
    smart.BuildColorManagedSmartRenderSegmentListNoPreviewFiles=[](SegmentInfoCallback add,void* ctx,csSDK_int32 id,PrTime tick,PrPixelFormat fmt,PrSDKColorSpaceID){
        assert(acquired==1 && id==15 && tick==step && fmt==i420);
        if(denial==1)return 1;
        int length=benchmark?3600:60;
        for(int i=0;i<(benchmark?5:2);i++){
            PrClipSegmentInfo part{};
            part.mClipID=i+1;
            part.mSegmentStartTime=shift+length*i*step+(denial==2&&i?step:0);
            part.mSegmentEndTime=shift+length*(i+1)*step;
            part.mClipStartTime=part.mSegmentStartTime;
            part.mClipEndTime=part.mSegmentEndTime;
            part.mMediaStartTime=(order[i]*length+freshOffset)*step;
            part.mMediaEndTime=part.mMediaStartTime+length*step;
            if(denial==3)part.mMediaEndTime+=step;
            if(denial==4)part.mSegmentOffset=7*step;
            if(denial==6 && i==0){part.mMediaStartTime-=step;part.mMediaEndTime-=step;}
            add(ctx,&part);
        }
        return 0;
    };
    basic.ReleaseSuite=[](const char*,int){--liveSuites;return 0;};
    ticks.GetTicksPerSecond=[](PrTime* t){*t=second; return 0;};
    info.GetExportSourceInfo=[](csSDK_uint32 id,PrExportSourceInfoSelector sel,PrParam* p){
        assert(id==19);
        switch(sel){
            case kExportInfo_VideoWidth:p->mInt32=w;break;
            case kExportInfo_VideoHeight:p->mInt32=h;break;
            case kExportInfo_VideoFrameRate:p->mInt64=step;break;
            case kExportInfo_VideoFieldType:p->mInt32=fields;break;
            case kExportInfo_PixelAspectNumerator:case kExportInfo_PixelAspectDenominator:p->mInt32=1;break;
            case kExportInfo_AudioChannelsType:p->mInt32=kPrAudioChannelType_Stereo;break;
            default:return 1;
        }
        return 0;
    };
    params.AddMultiGroup=[](csSDK_uint32,csSDK_int32* g){*g=0;return 0;};
    params.AddParamGroup=[](csSDK_uint32,csSDK_int32,const char*,const char*,const prUTF16Char*,csSDK_int32,csSDK_int32,csSDK_int32){return 0;};
    params.AddParam=[](csSDK_uint32,csSDK_int32,const char*,const exNewParamInfo* param){
        assert(param->paramType==exParamType_int || param->paramType==exParamType_bool);values[param->identifier]=param->paramValues;return 0;
    };
    params.ClearConstrainedValues=[](csSDK_uint32,csSDK_int32,const char* name){
        assert(!std::strcmp(name,"BloodVideoMode"));entries=0;return 0;
    };
    params.AddConstrainedValuePair=[](csSDK_uint32,csSDK_int32,const char* name,const exOneParamValueRec* value,const prUTF16Char* label){
        assert(!std::strcmp(name,"BloodVideoMode") && value->intValue==entries && *label);
        ++entries;return 0;
    };
    params.SetParamName=[](csSDK_uint32,csSDK_int32,const char* name,const prUTF16Char*){return int(!values.count(name));};
    params.GetParamValue=[](csSDK_uint32,csSDK_int32,const char* name,exParamValues* val){
        if(!values.count(name))return 1;*val=values[name];return 0;
    };
    seqV.MakeVideoRenderer=[](csSDK_uint32 id,csSDK_uint32* handle,PrTime inc){assert(id==19 && inc==step && !video);video++;*handle=101;return 0;};
    seqV.ReleaseVideoRenderer=[](csSDK_uint32 id,csSDK_uint32 handle){assert(id==19 && handle==101);video--;return 0;};
    seqV.RenderVideoFrame=[](csSDK_uint32 renderer,PrTime t,SequenceRender_ParamsRec* req,PrRenderCacheType cache,SequenceRender_GetFrameReturnRec* out){
        assert(renderer==101 && cache==kRenderCacheType_None);
        if(!copy)assert(t==shift+delivered*block()*step);
        int marker=delivered*block();
        out->repeatCount=hold;
        if(decline && planar){decline=false;planar=false;return 999;}
        assert(req->inWidth==w && req->inHeight==h && req->inCompositeOnBlack);
        assert(req->inRequestedPixelFormatArray[0]==(planar?((copy && !graphCase)?i420:nv12):PrPixelFormat_BGRA_4444_8u));
        assert(disposed==delivered);
        if(benchmark){
            constexpr int at[]={0,1800,3599};
            assert(delivered<15 && (t-shift)==(delivered/3*3600+at[delivered%3])*step);
            if(!delivered){
                yPlane.resize((w+16)*h);cbPlane.resize((w/2+4)*h/2);crPlane.resize((w/2+8)*h/2);
            }
            auto read=[](auto& dst,int rows,int bytes,int pitch){
                for(int y=0;y<rows;y++)images.read(reinterpret_cast<char*>(dst.data()+y*pitch),bytes);
                assert(images);
            };
            read(yPlane,h,w,w+16);read(cbPlane,h/2,w/2,w/2+4);read(crPlane,h/2,w/2,w/2+8);
            out->outFrame=reinterpret_cast<PPixHand>(yPlane.data());
            delivered++;return 0;
        }
        if(!delivered){
            rgb.resize(stride()*h);
            yPlane.resize((w+16)*h);
            cbPlane.resize((w/2+4)*h/2);
            crPlane.resize((w/2+8)*h/2);
            for(int y=0;y<h;y++){
                uint8_t *px=rgb.data()+stride()*(negative?y:h-1-y);
                for(int x=0;x<w;x++,px+=4){
                    px[0]=y<h/2?15:245;px[1]=x<w/2?28:224;px[2]=y<h/2?245:15;px[3]=255;
                    if(planar){
                        double luma=.2126*px[2]+.7152*px[1]+.0722*px[0];
                        yPlane[(w+16)*y+x]=std::lround(16+luma*219./255.);
                        cbPlane[(w/2+4)*(y/2)+x/2]=std::lround(128+(px[0]-luma)*112./(.9278*255.));
                        crPlane[(w/2+8)*(y/2)+x/2]=std::lround(128+(px[2]-luma)*112./(.7874*255.));
                    }
                }
            }
        }
        for(int y=h/2-20;y<h/2+20;y++)
            for(int bit=0;bit<10;bit++)memset(rgb.data()+stride()*y+4*(w/10)*bit,(marker>>bit)&1?255:0,w/10*4);
        if(planar)for(int y=h/2-20;y<h/2+20;y++){
            for(int bit=0;bit<10;bit++)memset(yPlane.data()+(w+16)*y+w/10*bit,(marker>>bit)&1?235:16,w/10);
            memset(cbPlane.data()+(w/2+4)*(y/2),128,w/2);
            memset(crPlane.data()+(w/2+8)*(y/2),128,w/2);
        }
        if(copy){
            assert(delivered<6 && planar);
            constexpr int probes[]={0,30,59,60,90,119};
            auto frame=(t-shift)/step;
            assert(frame==probes[delivered]);
            auto media=(frame+60)%120+freshOffset;
            if(denial==6 && frame<60)media--;
            images.clear();images.seekg(media*w*h*3/2);
            auto read=[](auto& dst,int rows,int bytes,int pitch){
                for(int y=0;y<rows;y++)images.read(reinterpret_cast<char*>(dst.data()+y*pitch),bytes);
                assert(images);
            };
            read(yPlane,h,w,w+16);read(cbPlane,h/2,w/2,w/2+4);read(crPlane,h/2,w/2,w/2+8);
            if(denial==5 && delivered==4)cbPlane[2]^=1;
        }
        out->outFrame=reinterpret_cast<PPixHand>(rgb.data());
        delivered++;
        return 0;
    };
    ppix.Dispose=[](PPixHand h){
        if(rawImage && h==rawImage){rawImage=nullptr;return 0;}
        assert(++disposed==delivered);return 0;
    };
    ppix.GetPixelFormat=[](PPixHand h,PrPixelFormat* fmt){
        *fmt=rawImage && h==rawImage?nv12:(planar?(bi?nv12:i420):PrPixelFormat_BGRA_4444_8u);return 0;
    };
    planes.GetYUV420PlanarBuffers=[](PPixHand handle,PrPPixBufferAccess mode,char** y,csSDK_uint32* sy,char** u,csSDK_uint32* su,char** v,csSDK_uint32* sv){
        assert(planar && mode==PrPPixBufferAccess_ReadOnly);
        if(rawImage && rawImage==handle){
            *y=(char*)rawY.data();*u=(char*)rawUV.data();*v=nullptr;
            *sy=w+16;*su=w+8;*sv=0;return 0;
        }
        if(bi){
            rawUV.resize(size_t(w+8)*h/2);
            for(int i=0;i<h/2;i++)for(int j=0;j<w/2;j++){
                rawUV[i*(w+8)+2*j]=cbPlane[i*(w/2+4)+j];
                rawUV[i*(w+8)+2*j+1]=crPlane[i*(w/2+8)+j];
            }
            *y=(char*)yPlane.data();*u=(char*)rawUV.data();*v=nullptr;
            *sy=w+16;*su=w+8;*sv=0;return 0;
        }
        *sy=w+16;*su=w/2+4;*sv=w/2+8;
        *y=reinterpret_cast<char*>(yPlane.data());
        *u=reinterpret_cast<char*>(cbPlane.data());
        *v=reinterpret_cast<char*>(crPlane.data());
        return 0;
    };
    ppix.GetBounds=[](PPixHand,prRect* r){r->right=w-(wrongSize?1:0);r->bottom=h;return 0;};
    ppix.GetRowBytes=[](PPixHand,csSDK_int32* bytes){*bytes=negative?-stride():stride();return 0;};
    ppix.GetPixels=[](PPixHand,PrPPixBufferAccess access,char** data){
        assert(access==PrPPixBufferAccess_ReadOnly);*data=reinterpret_cast<char*>(rgb.data())+(negative?(h-1)*stride():0);return 0;
    };
    seqA.MakeAudioRenderer=[](csSDK_uint32 id,PrTime t,PrAudioChannelType layout,PrAudioSampleType type,float hz,csSDK_uint32* key){
        assert(id==19 && t==shift && layout==kPrAudioChannelType_Stereo && type==kPrAudioSampleType_32BitFloat && hz==48000);
        audio++;*key=102;return 0;
    };
    seqA.ReleaseAudioRenderer=[](csSDK_uint32 id,csSDK_uint32 key){assert(id==19 && key==102);audio--;return 0;};
    seqA.GetMaxBlip=[](csSDK_uint32 key,PrTime t,csSDK_int32* n){assert(key==102 && t==step);*n=997;return 0;};
    seqA.GetAudio=[](csSDK_uint32 key,csSDK_uint32 n,float** pcm,char clip){
        assert(key==102 && n<=997 && clip);
        for(unsigned i=0;i<n;i++){
            int at=pulled++%48000;
            if(invalidMix){
                pcm[0][i]=invalidMix==1?0:NAN;pcm[1][i]=0;continue;
            }
            if(benchmark){
                pcm[0][i]=at<2880?.08*std::sin(at*440.*2*M_PI/48000):0;
                pcm[1][i]=(at>=24000 && at<26880)?.08*std::sin(at*880.*2*M_PI/48000):0;
                continue;
            }
            pcm[0][i]=at<2400?.4f:0;
            pcm[1][i]=(at>=24000 && at<26400)?-.3f:0;
        }
        return 0;
    };
    progress.UpdateProgressPercent=[](csSDK_uint32 id,float pct){
        assert(id==19 && pct>=progressFraction && pct<=1);
        progressFraction=pct;
        if(abortJob && delivered==3)return int(exportReturn_Abort);
        if(!push && pct>0 && !paused)return int(suiteError_ExporterSuspended);
        return 0;
    };
    progress.WaitForResume=[](csSDK_uint32){paused=true;return 0;};
    errors.SetErrorString=[](const char* text,csSDK_uint32 id){assert(id==19);failure=text;return 0;};
    files.GetPlatformPath=[](csSDK_uint32 id,csSDK_int32* n,prUTF16Char* s){
        assert(id==91);
        if(s){assert(*n>=int(output.size()));std::copy(output.begin(),output.end(),s);}
        *n=int(output.size());return 0;
    };
}
}
int main(int argc,char** argv){
    if(argc!=3 && argc!=4)return 2;
    @autoreleasepool{
        auto image=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);
        if(!image){std::cerr<<dlerror()<<'\n';return 1;}
        auto exportProc=reinterpret_cast<ExportEntryFunc>(dlsym(image,"xSDKExport"));
        assert(exportProc);
        setup();
        exportStdParms stdArgs{};stdArgs.interfaceVer=EXPORTMOD_VERSION;stdArgs.getSPBasicSuite=[](){return &basic;};
        auto invoke=[&](int selector,void* rec){return exportProc(selector,&stdArgs,rec,nullptr);};
        exExporterInfoRec intro{};
        assert(!invoke(exSelStartup,&intro) && intro.canExportAudio && intro.canExportVideo && intro.doesNotSupportAudioOnly);
        exExporterInstanceRec app{};app.exporterPluginID=19;app.fileType=intro.fileType;
        assert(!invoke(exSelBeginInstance,&app) && app.privateData);
        auto connect=[&](auto& r){r.exporterPluginID=19;r.privateData=app.privateData;};
        assert(intro.supportsColorManagement);
        exQueryExportColorSpaceRec colorRequest{};connect(colorRequest);
        auto& target=colorRequest.outExportColorSpace;
        target.outSEICodesRec=prSEIColorCodesRec(9,16,9,10,true,true,true);
        assert(!invoke(exSelQueryExportColorSpace,&colorRequest));
        auto& sei=target.outSEICodesRec;
        assert(target.outColorSpaceType==kPrSDKColorSpaceType_SEITags && sei.bitDepth==8 &&
            sei.matrixEquationsCode==1 && sei.transferCharacteristicCode==1 && sei.colorPrimariesCode==1 &&
            !sei.isRGB && !sei.isFullRange && !sei.isSceneReferred);
        exGenerateDefaultParamRec defaults{};connect(defaults);
        assert(!invoke(exSelGenerateDefaultParams,&defaults));
        exPostProcessParamsRec post{};connect(post);
        assert(!invoke(exSelPostProcessParams,&post) && entries==7);
        assert(!invoke(exSelPostProcessParams,&post) && entries==7);
        auto &route=values.at("BloodVideoMode").value.intValue;
        assert(route==Automatic && values.size()==4);
        exQueryOutputSettingsRec shape{};connect(shape);
        shape.inExportAudio=shape.inExportVideo=1;
        assert(!invoke(exSelQueryOutputSettings,&shape));
        assert(shape.outVideoWidth==w && shape.outVideoFrameRate==step && shape.outAudioSampleRate==48000 && shape.outBitratePerSecond==15192);
        exParamSummaryRec summary{};connect(summary);summary.exportVideo=summary.exportAudio=1;
        assert(!invoke(exSelGetParamSummary,&summary) && *summary.videoSummary && *summary.audioSummary);
        exQueryExportFileExtensionRec suffix{};connect(suffix);
        assert(!invoke(exSelQueryExportFileExtension,&suffix) && suffix.outFileExtension[2]=='4');
        int baseline=liveSuites;
        auto run=[&](const char* leaf,int frames,int expected,bool modern){
            repeatUpdates=events=0;
            managedCalls=oldManagedCalls=delivered=disposed=pulled=0;progressFraction=0;paused=false;failure.clear();
            auto path=std::string(argv[2])+"/"+leaf;
            NSString* txt=[NSString stringWithUTF8String:path.c_str()];
            output.assign(txt.length+1,0);
            [txt getCharacters:reinterpret_cast<unichar*>(output.data()) range:NSMakeRange(0,txt.length)];
            auto job=[&](int sel,auto& r){
                connect(r);r.exportVideo=r.exportAudio=1;r.fileObject=91;r.startTime=shift;r.endTime=shift+step*frames;
                // Both selectors exercise front-index reservation. Also cover
                // metadata disabled and single-frame, video-only timelines.
                r.reserveMetaDataSpace=std::getenv("BLOOD_NO_RESERVE")?0:14406;
                if(!std::strcmp(leaf,"Render single.mp4"))r.exportAudio=0;
                if(managed)r.exportColorSpaceID=colorToken;
                return invoke(sel,&r);
            };
            exDoExportRec a{};exDoExportRec2 b{};
            if(outputLUT)b.exportLUTID=lutToken;
            int result=modern?job(exSelExport2,b):job(exSelExport,a);
            if(result!=expected){std::cerr<<"Expected "<<expected<<", got "<<result<<": "<<failure<<'\n';return false;}
            assert(!audio && !video && !acquired && !nodeRefs && !rawImage && liveSuites==baseline && disposed==delivered);
            struct stat st{};
            bool exists=!lstat(path.c_str(),&st);
            if(expected==0){
                assert(exists && progressFraction==1 && delivered==(benchmark?15:copy?6:(frames+block()-1)/block()) && (push || paused));
                assert(managed?((push&&!outputLUT) || oldManagedCalls+managedCalls>=delivered):(!managedCalls && !oldManagedCalls));
                assert(pulled==(!std::strcmp(leaf,"Render single.mp4")?0:(frames*step*48000+second/2)/second));
            }else if(expected!=exportReturn_ErrVideoEncoderCreation)assert(!exists);
            std::cout<<leaf<<" status "<<result<<" pictures "<<disposed<<" samples "<<pulled<<" "<<failure<<"\n";
            return true;
        };
        if(argc==4 && std::getenv("BLOOD_HOST_SHORT")){
            freshOffset=std::atoi(std::getenv("BLOOD_HOST_SHORT"));
            assert(freshOffset>=0 && freshOffset<=60);
            planar=copy=true;
            source=argv[3];w=640;h=360;
            images.open(std::string(argv[2])+"/Frames.yuv",std::ios::binary);assert(images);
            values.at("BloodRateMbps").value.intValue=4;
            bool reject=std::getenv("BLOOD_HOST_REJECT")!=nullptr;
            bool reuse=std::getenv("BLOOD_HOST_COPY")!=nullptr;
            bool match=std::getenv("BLOOD_HOST_MATCH")!=nullptr;
            assert(!(reuse && match));
            route=match?Match:reuse?Reuse:Fast;
            bool ok=run("Fresh.mp4",120,reject?exportReturn_ErrCodecBadInput:0,true);
            if(reject){
                if(reuse && freshOffset)assert(delivered<=3);
                else assert(!delivered);
            }
            else assert(delivered==6);
            assert(!invoke(exSelEndInstance,&app) && !app.privateData);
            assert(!invoke(exSelShutdown,nullptr) && !liveSuites);
            return ok?0:1;
        }
        if(argc==4){
            benchmark=planar=copy=true;
            source=argv[3];w=3840;h=2160;
            images.open(std::string(argv[2])+"/Frames.yuv",std::ios::binary);assert(images);
            values.at("BloodRateMbps").value.intValue=76;
            bool fresh=std::getenv("BLOOD_HOST_FRESH")!=nullptr;
            bool match=std::getenv("BLOOD_HOST_MATCH")!=nullptr;
            route=match?Match:fresh?Fast:Reuse;
            bool ok=run(match?"Matched.mp4":fresh?"Fresh.mp4":"Reuse.mp4",18000,0,true);
            assert(!invoke(exSelEndInstance,&app) && !app.privateData);
            assert(!invoke(exSelShutdown,nullptr) && !liveSuites);
            return ok?0:1;
        }
        route=-1;assert(run("Invalid menu low.mp4",60,exportReturn_ErrCodecBadInput,true));
        route=7;assert(run("Invalid menu high.mp4",60,exportReturn_ErrCodecBadInput,true));
        route=Render;
        missing=true;assert(run("missing.mp4",60,exportReturn_InternalError,true));missing=false;
        fields=prFieldsUpperFirst;assert(run("interlaced.mp4",60,exportReturn_ErrCodecBadInput,false));fields=0;
        wrongSize=true;assert(run("bad-size.mp4",60,exportReturn_ErrInvalidPixelFormat,true));wrongSize=false;
        abortJob=true;assert(run("cancel.mp4",60,exportReturn_Abort,false));abortJob=false;
        assert(!values.at("BloodAdobeAudio").value.intValue);
        assert(run("Pr.mp4",60,0,false));
        invalidMix=1;assert(run("Silent mix.mp4",60,exportReturn_ErrAudioEncoder,true));
        invalidMix=2;assert(run("Nonfinite mix.mp4",60,exportReturn_ErrAudioEncoder,true));
        invalidMix=0;
        route=Parallel;
        assert(run("Render RGB.mp4",60,0,false));
        assert(run("Render single.mp4",1,0,true));
        route=Render;
        values.at("BloodAdobeAudio").value.intValue=1;
        assert(!invoke(exSelQueryOutputSettings,&shape) && shape.outBitratePerSecond==15320);
        if(std::getenv("BLOOD_TEST_MEDIA_ENCODER"))assert(run("Pr Adobe AAC.mp4",60,0,true));
        values.at("BloodAdobeAudio").value.intValue=0;
        assert(run("Pr.mp4",60,exportReturn_ErrVideoEncoderCreation,true));
        negative=true;
        seqV.RenderVideoFrameAndConformToPixelFormat=[](csSDK_uint32 id,PrTime t,SequenceRender_ParamsRec* request,PrRenderCacheType cache,PrPixelFormat fmt,SequenceRender_GetFrameReturnRec* result){
            assert(fmt==(planar?((copy && !graphCase)?i420:nv12):PrPixelFormat_BGRA_4444_8u));return seqV.RenderVideoFrame(id,t,request,cache,result);
        };
        w=3840;h=2160;values["BloodRateMbps"].value.intValue=76;
        route=Constant;
        assert(run("UHD.mp4",90,0,true));
        route=Render;
        w=640;h=360;step=second*1001/30000;
        assert(run("Pr fractional.mp4",91,0,true));
        route=Parallel;
        assert(run("Render fractional.mp4",91,0,true));
        route=Render;
        planar=true;step=second/30;
        assert(run("Planar.mp4",60,0,true));
        bi=true;
        assert(run("NV12.mp4",60,0,true));
        route=Parallel;
        assert(run("Render planar.mp4",60,0,true));
        w=3840;h=2160;values["BloodRateMbps"].value.intValue=76;
        assert(run("Render UHD.mp4",90,0,true));
        w=640;h=360;values["BloodRateMbps"].value.intValue=15;
        route=Render;
        bi=false;decline=true;
        assert(run("Fallback.mp4",60,0,true));assert(!decline);
        managed=true;hold=3;step=second*1001/30000;
        assert(run("No managed renderer.mp4",61,exportReturn_ErrColorSpace,false));
        seqV.RenderColorManagedVideoFrameAndConformToPixelFormat=[](csSDK_uint32 id,PrTime t,SequenceRender_ParamsRecExt* req,PrRenderCacheType cache,PrPixelFormat fmt,SequenceRender_GetFrameReturnRec* out){
            oldManagedCalls++;
            assert(!outputLUT);
            return manage(id,t,req,cache,fmt,out);
        };
        assert(run("RGB holds.mp4",61,0,false) && oldManagedCalls==21);
        outputLUT=true;
        assert(run("LUT unavailable.mp4",61,exportReturn_ErrColorSpace,true));
        seqV.RenderColorManagedVideoFrameAndConformToPixelFormat2=[](csSDK_uint32 id,PrTime t,SequenceRender_ParamsRecExt2* req,PrRenderCacheType cache,PrPixelFormat fmt,SequenceRender_GetFrameReturnRec* out){
            managedCalls++;
            assert(!memcmp(&req->inPrSDKLUTID,outputLUT?&lutToken:&kPrSDKLUTID_Invalid,sizeof(lutToken)));
            return manage(id,t,req,cache,fmt,out);
        };
        managed=false;
        assert(run("LUT no profile.mp4",61,exportReturn_ErrColorSpace,true));
        managed=planar=true;step=second/30;hold=4;
        assert(run("Planar holds.mp4",62,0,true) && managedCalls==16);
        route=Parallel;
        assert(run("Render LUT and holds.mp4",62,0,true) && managedCalls==16);
        abortJob=true;assert(run("Cancel render.mp4",60,exportReturn_Abort,true));abortJob=false;
        route=Render;
        abortJob=true;assert(run("Cancel hold.mp4",60,exportReturn_Abort,true));abortJob=false;
        hold=0;decline=true;
        assert(run("Managed retry.mp4",30,0,true) && !decline && managedCalls==31 && !oldManagedCalls);
        bi=planar=push=true;outputLUT=false;hold=11;step=second*1001/30000;
        assert(run("Host loop.mp4",91,0,true) && repeatUpdates==16 && !managedCalls);
        route=Parallel;
        assert(run("Render push.mp4",91,0,true) && repeatUpdates==16 && !managedCalls);
        badPush=1;
        assert(run("Render rejected.mp4",91,exportReturn_ErrInputBuffer,true));
        route=Render;
        for(badPush=1;badPush<=6;badPush++){
            assert(run("Rejected callback.mp4",91,badPush>=5?exportReturn_Abort:exportReturn_ErrInputBuffer,true));
            assert(events==(badPush>=5?0:1));
        }
        badPush=hold=0;step=second/30;
        route=Automatic;
        outputLUT=true;
        assert(run("Auto LUT.mp4",60,0,true) && managedCalls==60);
        route=Render;
        outputLUT=false;
        assert(run("Host zero repeat.mp4",60,0,false) && !managedCalls && !repeatUpdates);
        outputLUT=true;
        assert(run("LUT with push available.mp4",60,0,true) && managedCalls==60);
        bi=push=false;
        planar=copy=true;
        source=std::string(argv[2])+"/Source.mp4";
        images.open(std::string(argv[2])+"/Frames.yuv",std::ios::binary);assert(images);
        route=Reuse;
        assert(run("Refuse LUT passthrough.mp4",120,exportReturn_ErrColorSpace,true));
        outputLUT=false;
        assert(run("Reuse.mp4",120,0,true) && managedCalls==6);
        for(denial=1;denial<=6;denial++)assert(run("Rejected.mp4",120,exportReturn_ErrCodecBadInput,true));
        denial=0;
        abortJob=true;assert(run("Stopped.mp4",120,exportReturn_Abort,true));abortJob=false;
        configureGraph();
        assert(run("Graph.mp4",120,0,true) && managedCalls==6);
        route=Fast;
        values.at("BloodRateMbps").value.intValue=4;
        outputLUT=true;
        assert(run("Fresh LUT.mp4",120,exportReturn_ErrColorSpace,true));
        outputLUT=false;
        assert(run("Fresh.mp4",120,0,true) && managedCalls==6);
        route=Match;
        outputLUT=true;assert(run("Match LUT.mp4",120,exportReturn_ErrColorSpace,true));outputLUT=false;
        assert(run("Match.mp4",120,0,true) && managedCalls==6);
        abortJob=true;assert(run("Match canceled.mp4",120,exportReturn_Abort,true));abortJob=false;
        route=Fast;
        abortJob=true;assert(run("Fresh canceled.mp4",120,exportReturn_Abort,true));abortJob=false;
        source=std::string(argv[2])+"/Matrix only.mp4";
        assert(run("Fresh matrix.mp4",120,0,true) && managedCalls==6);
        route=Reuse;
        assert(run("Incomplete metadata copy.mp4",120,exportReturn_ErrCodecBadInput,true));
        route=Fast;
        source=std::string(argv[2])+"/Other color.mp4";
        assert(run("Reject conflicting color.mp4",120,exportReturn_ErrCodecBadInput,true));
        source=std::string(argv[2])+"/Source.mp4";
        secondSource=std::string(argv[2])+"/Second source.mp4";
        assert(run("Two fresh.mp4",120,0,true) && managedCalls==6);
        graphFault=32;assert(run("Duplicate identity.mp4",120,exportReturn_ErrCodecBadInput,true) && !delivered);
        graphFault=0;
        route=Match;
        assert(run("Two matched.mp4",120,0,true) && managedCalls==6);
        route=Automatic;
        assert(run("Auto two.mp4",120,0,true) && managedCalls==6);
        graphFault=30;
        assert(run("Auto pixels.mp4",120,exportReturn_ErrCodecBadInput,true) && delivered==1);
        graphFault=0;route=Reuse;
        assert(run("Unsafe multi reuse.mp4",120,exportReturn_ErrCodecBadInput,true) && !delivered);
        route=Fast;
        secondSource=std::string(argv[2])+"/Other color.mp4";
        assert(run("Second source HDR.mp4",120,exportReturn_ErrCodecBadInput,true) && !delivered);
        secondSource.clear();
        graphFault=4;assert(run("Fresh graph.mp4",120,exportReturn_ErrCodecBadInput,true) && !delivered);
        graphFault=30;assert(run("Fresh pixels.mp4",120,exportReturn_ErrCodecBadInput,true) && delivered==1);
        route=Reuse;
        for(graphFault=1;graphFault<=26;graphFault++){
            assert(run("Unsafe graph.mp4",120,exportReturn_ErrCodecBadInput,true) && !delivered);
        }
        std::cout<<"Refused "<<graphFault-1<<" potentially changed graphs before requesting frames.\n";
        for(graphFault=27;graphFault<=31;graphFault++)
            assert(run("Source mismatch.mp4",120,exportReturn_ErrCodecBadInput,true) && delivered==1);
        std::cout<<"Refused decoder errors, missing input, an isolated pixel, a global shift and a changed native chroma sample.\n";
        assert(!invoke(exSelEndInstance,&app) && !app.privateData);
        assert(!invoke(exSelShutdown,nullptr) && !liveSuites);
        dlclose(image);
    }
}
