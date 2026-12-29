// AEIO output adapter. AE renders the comp and mixes audio. No project parsing here.
#import <Foundation/Foundation.h>
#include <AEConfig.h>
#include <AE_GeneralPlug.h>
#include <AE_IO.h>
#include "Suite.hpp"
#include "Movie.hpp"
#include <mutex>
#include <memory>
#include <map>
#include <cmath>
#include <numeric>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <cstdarg>

namespace {
using blood::Suite;
using blood::chars;
using Data=AEIO_BasicData;
using Spec=AEIO_OutSpecH;
void trace(const char* fmt,...){
    if(!std::getenv("BLOOD_PLUGIN_TRACE")) return;
    va_list args;
    va_start(args,fmt);
    std::fprintf(stderr,"[Blood/AE] ");
    std::vfprintf(stderr,fmt,args);
    std::fprintf(stderr,"\n");
    va_end(args);
}
struct Problem { A_Err code; std::string reason; };
void check(A_Err code,const char* reason){ if(code) throw Problem{code,reason}; }
template<class F> A_Err guard(Data* data,F invoke){
    @autoreleasepool {
        @try {
            try {
                if(!data || !data->pica_basicP)return AEIO_Err_INITIALIZE_FAILED;
                return invoke();
            } catch(const Problem& e){
                trace("Error %d: %s",int(e.code),e.reason.c_str());
                if(data && data->msg_func && e.code!=AEIO_Err_USER_CANCEL) data->msg_func(e.code,e.reason.c_str());
                return e.code;
            } catch(const blood::MissingSuite& e){
                trace("Missing suite %s",e.name);
                return AEIO_Err_INITIALIZE_FAILED;
            } catch(...) {return AEIO_Err_INITIALIZE_FAILED;}
        } @catch(NSException* ex){return AEIO_Err_INCONSISTENT_PARAMETERS;}
    }
}
struct Services {
    SPBasicSuite* sp;
    Suite<AEGP_IOOutSuite6> spec;
    Suite<AEGP_MemorySuite1> memory;
    explicit Services(Data* host):sp(const_cast<SPBasicSuite*>(host->pica_basicP)),
        spec(sp,kAEGPIOOutSuite,kAEGPIOOutSuiteVersion6),
        memory(sp,kAEGPMemorySuite,kAEGPMemorySuiteVersion1){}
    AEIO_Handle options(Data* d){
        AEGP_MemHandle h=nullptr;
        check(memory->AEGP_NewMemHandle(d->aegp_plug_id,"Blood MP4",sizeof(uint32_t),AEGP_MemFlag_CLEAR,&h),"Output option storage is unavailable.");
        return h;
    }
    std::string path(Spec out){
        AEGP_MemHandle h=nullptr;
        A_Boolean reserved=false;
        check(spec->AEGP_GetOutSpecFilePath(out,&h,&reserved),"Choose a local MP4 path.");
        if(!h) throw Problem{AEIO_Err_BAD_FILENAME,"No output filename."};
        struct Owned {
            const AEGP_MemorySuite1* service;
            AEGP_MemHandle handle;
            bool locked=false;
            ~Owned(){ if(locked)service->AEGP_UnlockMemHandle(handle);service->AEGP_FreeMemHandle(handle); }
        } owned{memory.operator->(),h};
        trace("File reserved %d",int(reserved));
        if(reserved) throw Problem{AEIO_Err_BAD_FILENAME,"Choose a new, unreserved output file."};
        AEGP_MemSize bytes=0;
        check(memory->AEGP_GetMemHandleSize(h,&bytes),"Cannot read path length.");
        void* raw=nullptr;
        check(memory->AEGP_LockMemHandle(h,&raw),"Cannot access output path.");
        owned.locked=true;
        if(!raw || !bytes || bytes%2 || bytes>131072)throw Problem{AEIO_Err_BAD_FILENAME,"Unsupported file path."};
        const unichar* text=static_cast<const unichar*>(raw);
        size_t n=std::find(text,text+bytes/2,0)-text;
        NSString *file=[[NSString alloc] initWithCharacters:text length:n];
        if(!file.isAbsolutePath || !file.fileSystemRepresentation)throw Problem{AEIO_Err_BAD_FILENAME,"Choose an absolute output path."};
        return file.fileSystemRepresentation;
    }
};
struct Output {
    std::mutex lock;
    blood::Movie movie;
    blood::PCM packing=blood::PCM::Short;
    int64_t samples=0;
    int64_t initialIndex=-1;
    bool aborted=false;
    A_Time startTime{},duration{};
    bool adjustedEnd=false;
    bool validEndpoint(int64_t count) const {
        const auto& p=movie.plan();
        return be_stream_endpoint(p.total_samples,count,duration.value,duration.scale,p.sample_rate)==1 && !benc_last_trap_code();
    }
    void configure(Services& services,Spec out,bool adobeSound){
        auto io=services.spec.operator->();
        A_long width=0,height=0;
        A_Fixed rate=0;
        check(io->AEGP_GetOutSpecDimensions(out,&width,&height),"Missing output dimensions.");
        check(io->AEGP_GetOutSpecDuration(out,&duration),"Missing output duration.");
        check(io->AEGP_GetOutSpecFPS(out,&rate),"Missing frame rate.");
        check(io->AEGP_GetOutSpecStartTime(out,&startTime),"Missing start time.");
        double fps=double(rate)/65536.;
        if(!duration.scale || duration.value<=0 || fps<1 || fps>120.001)
            throw Problem{AEIO_Err_INVALID_TIME,"Select a non-empty comp at 1 to 120 fps."};
        blood::Plan p{};
        p.width=width;p.height=height;p.mbps=15;
        // Normalize A_Fixed frame rates, including fractional broadcast standards.
        p.scale=1000;p.fps=std::llround(fps*1000);
        for(int base:{24000,30000,48000,60000,120000}){
            if(std::abs(fps-double(base)/1001)<0.0001){p.fps=base;p.scale=1001;break;}
        }
        auto factor=std::gcd(p.fps,p.scale);
        p.fps/=factor;p.scale/=factor;
        double count=double(duration.value)*p.fps/(double(duration.scale)*p.scale);
        p.frames=std::llround(count);
        if(std::abs(count-p.frames)>.01)throw Problem{AEIO_Err_INVALID_TIME,"Expected a whole number of frames at the comp rate."};
        AEGP_RQItemRefH rq=nullptr;
        AEGP_OutputModuleRefH om=nullptr;
        // StartAdding may receive a detached copy with no queue-item handle.
        // Use the callback's media description when the host cannot associate
        // it with an entry in the live queue.
        AEGP_OutputTypes enabled=0;
        auto attached=io->AEGP_GetOutSpecOutputModule &&
            !io->AEGP_GetOutSpecOutputModule(out,&rq,&om) && rq && om;
        if(attached){
            Suite<AEGP_OutputModuleSuite4> modules(services.sp,kAEGPOutputModuleSuite,kAEGPOutputModuleSuiteVersion4);
            check(modules->AEGP_GetEnabledOutputs(rq,om,&enabled),"Cannot determine enabled tracks.");
        }else{
            AEIO_SndChannels tracks=0;
            A_FpLong sampleRate=0;
            auto soundStatus=io->AEGP_GetOutSpecSoundChannels(out,&tracks);
            auto rateStatus=io->AEGP_GetOutSpecSoundRate(out,&sampleRate);
            trace("Detached output, audio channels %d [%d], rate %.3f [%d]",int(tracks),int(soundStatus),sampleRate,int(rateStatus));
            enabled=AEGP_OutputType_VIDEO;
            check(soundStatus,"Cannot read the channel count from this copy of the output settings.");
            if(tracks<0)throw Problem{AEIO_Err_INCONSISTENT_PARAMETERS,"Invalid channel count."};
            if(tracks>0){
                check(rateStatus,"Missing audio rate in the output settings.");
                enabled|=AEGP_OutputType_AUDIO;
            }
        }
        trace("Format %d x %d, fps %.9f, duration %d/%u, frames %lld, enabled %d, start %d/%u",int(width),int(height),fps,int(duration.value),unsigned(duration.scale),p.frames,int(enabled),int(startTime.value),unsigned(startTime.scale));
        if(!(enabled&AEGP_OutputType_VIDEO))throw Problem{AEIO_Err_INCONSISTENT_PARAMETERS,"Video must be enabled."};
        if(enabled&AEGP_OutputType_AUDIO){
            A_FpLong hz=0;
            AEIO_SndChannels channels=0;
            AEIO_SndEncoding format=0;
            AEIO_SndSampleSize bytes=0;
            check(io->AEGP_GetOutSpecSoundRate(out,&hz),"Unknown audio rate.");
            check(io->AEGP_GetOutSpecSoundChannels(out,&channels),"Unknown channel count.");
            check(io->AEGP_GetOutSpecSoundEncoding(out,&format),"Unknown PCM encoding.");
            check(io->AEGP_GetOutSpecSoundSampleSize(out,&bytes),"Unknown PCM size.");
            trace("Audio %.1f Hz, %d channels, type %d, bytes %d",hz,int(channels),int(format),int(bytes));
            if(bytes==2 && format==AEIO_E_SIGNED_PCM) packing=blood::PCM::Short;
            else if(bytes==1 && format==AEIO_E_UNSIGNED_PCM) packing=blood::PCM::UnsignedByte;
            else if(bytes==4 && format==AEIO_E_SIGNED_FLOAT) packing=blood::PCM::Float;
            else throw Problem{AEIO_Err_INCONSISTENT_PARAMETERS,"Select 16-bit PCM or 32-bit float audio."};
            p.sample_rate=std::llround(hz);p.channels=channels;
        }
        if(!movie.start(services.path(out),p,nullptr,false,true,adobeSound?192:0))throw Problem{AEIO_Err_INITIALIZE_FAILED,movie.error()};
        if(!attached && movie.permitPartialEnd(duration.value,duration.scale))
            trace("Host may submit a final partial frame for a rounded endpoint.");
    }
};
// Only active spans live here. Independent output modules can render concurrently.
std::mutex pool;
std::map<Spec,std::shared_ptr<Output>> jobs;
std::shared_ptr<Output> findJob(Spec out,bool take=false){
    std::lock_guard lock(pool);
    auto it=jobs.find(out);
    if(it==jobs.end())return {};
    auto state=it->second;
    if(take)jobs.erase(it);
    return state;
}
A_Err startMovie(Data* d,Spec out,A_long flags,bool adobeSound){
    return guard(d,[&]()->A_Err{
        trace("Start flags %d",int(flags));
        auto session=std::make_shared<Output>();
        Services services(d);
        session->configure(services,out,adobeSound);
        std::lock_guard lock(pool);
        if(!jobs.emplace(out,session).second)return AEIO_Err_INAPPROPRIATE_ACTION;
        return 0;
    });
}
A_Err frame(Data* d,Spec out,A_long index,A_long n,const PF_EffectWorld* src,
            const A_LPoint*,A_Boolean compressed,AEIO_InterruptFuncs* interrupt){
    return guard(d,[&]()->A_Err{
        auto job=findJob(out);
        if(!job)return AEIO_Err_INAPPROPRIATE_ACTION;
        std::lock_guard lock(job->lock);
        if(job->aborted)return AEIO_Err_USER_CANCEL;
        if(interrupt && interrupt->abort0 && interrupt->abort0(interrupt->refcon)){
            job->aborted=true;
            job->movie.cancel();
            return AEIO_Err_USER_CANCEL;
        }
        const auto& p=job->movie.plan();
        if(p.next_picture<3 || p.next_picture>=p.frames-1)trace("Frame %d count %d, expected %lld. Compressed %d",int(index),int(n),p.next_picture,int(compressed));
        if(compressed || !src || !src->data || PF_WORLD_IS_DEEP(src) || src->width!=p.width || src->height!=p.height || src->rowbytes<p.width*4){
            job->aborted=true;
            throw Problem{AEIO_Err_BAD_BMWORLD,"Use RGB, Millions of Colors without alpha."};
        }
        if(!p.next_picture)job->initialIndex=index;
        int64_t count=(n>1 && n!=p.frames)?n:1;
        if(!job->movie.frame(int64_t(index)-job->initialIndex,count,src->data,src->rowbytes,int64_t(src->rowbytes)*src->height,blood::Layout::ARGB)){
            job->aborted=true;
            throw Problem{AEIO_Err_BAD_BMWORLD,job->movie.error()};
        }
        return 0;
    });
}
A_Err sound(Data* d,Spec out,const A_Time* time,A_u_long n,const void* data){
    return guard(d,[&]()->A_Err{
        auto job=findJob(out);
        if(!job)return AEIO_Err_INAPPROPRIATE_ACTION;
        std::lock_guard lock(job->lock);
        if(job->aborted)return AEIO_Err_USER_CANCEL;
        if(!n)return 0;
        const auto& p=job->movie.plan();
        if(p.next_sample<6000 || n+p.next_sample>=p.total_samples)trace("Sound %u samples @ %d/%u (expected %lld)",unsigned(n),int(time?time->value:0),unsigned(time?time->scale:0),p.next_sample);
        if(!time || !time->scale || !data || !p.channels || job->adjustedEnd){
            job->aborted=true;
            throw Problem{AEIO_Err_INVALID_TIME,"Unexpected sound input."};
        }
        int64_t pos=std::llround(double(time->value)*p.sample_rate/time->scale);
        if(!p.next_sample)job->samples=pos;
        if(p.next_sample+n==p.total_samples+1 && job->validEndpoint(p.next_sample+n)){
            // Never shift later chunks. This one is the final chunk.
            --n;job->adjustedEnd=true;
            trace("Rounded the audio endpoint down by one sample.");
        }
        if(pos-job->samples!=p.next_sample || (n && !job->movie.audio(p.next_sample,n,data,job->packing))){
            job->aborted=true;
            throw Problem{AEIO_Err_INVALID_TIME,job->movie.error().empty()?"Expected contiguous audio.":job->movie.error()};
        }
        return 0;
    });
}
A_Err end(Data* d,Spec out,A_long flags){
    return guard(d,[&]()->A_Err{
        auto job=findJob(out,true);
        if(!job)return 0;
        std::lock_guard lock(job->lock);
        trace("End flags %d, %lld frames, %lld audio samples.",int(flags),job->movie.plan().next_picture,job->movie.plan().next_sample);
        if(job->aborted)return 0;
        const auto& p=job->movie.plan();
        if(p.channels && p.next_picture==p.frames && p.next_sample==p.total_samples-1 &&
            job->validEndpoint(p.next_sample)){
            // A single quiet sample puts the end on the video time base.
            float zero[2]={};
            if(!job->movie.audio(p.next_sample,1,zero,blood::PCM::Float))
                throw Problem{AEIO_Err_INVALID_TIME,job->movie.error()};
            trace("Rounded the audio endpoint up by one sample.");
        }
        if(!job->movie.finish())throw Problem{AEIO_Err_INCONSISTENT_PARAMETERS,job->movie.error()};
        trace("Completed MP4.");
        return 0;
    });
}
A_Err init(Data* d,Spec out,A_Boolean* interacted){
    return guard(d,[&]()->A_Err{
        if(interacted)*interacted=0;
        Services host(d);
        auto h=host.options(d);
        void* previous=nullptr;
        auto e=host.spec->AEGP_SetOutSpecOptionsHandle(out,h,&previous);
        if(e)host.memory->AEGP_FreeMemHandle(h);
        else if(previous)host.memory->AEGP_FreeMemHandle(static_cast<AEGP_MemHandle>(previous));
        trace("Options %d",int(e));
        return e;
    });
}
A_Err flat(Data* d,Spec,AEIO_Handle* h){
    return guard(d,[&]()->A_Err{
        if(!h)return AEIO_Err_INCONSISTENT_PARAMETERS;
        *h=Services(d).options(d);
        return 0;
    });
}
A_Err dispose(Data* d,void* raw){
    return guard(d,[&]()->A_Err{
        if(!raw)return 0;
        return Services(d).memory->AEGP_FreeMemHandle(static_cast<AEGP_MemHandle>(raw));
    });
}
A_Err stop(AEGP_GlobalRefcon,AEGP_DeathRefcon){
    std::lock_guard lock(pool);
    jobs.clear();
    return 0;
}
AEIO_FunctionBlock4 callbacks(){
    AEIO_FunctionBlock4 fn{};
    fn.AEIO_InitOutputSpec=init;
    fn.AEIO_GetFlatOutputOptions=flat;
    fn.AEIO_DisposeOutputOptions=dispose;
    fn.AEIO_UserOptionsDialog=[](Data*,Spec,const PF_EffectWorld*,A_Boolean* touched)->A_Err{if(touched)*touched=0;return 0;};
    fn.AEIO_GetOutputInfo=[](Data*,Spec,AEIO_Verbiage* text)->A_Err{
        if(text){
            *text={};
            chars(text->name,"Blood H.264");
            chars(text->type,"H.264 Main, MP4");
            chars(text->sub_type,"Rec. 709, 15 Mbps VBR, AAC for enabled audio");
        }
        return 0;
    };
    fn.AEIO_OutputInfoChanged=[](Data*,Spec)->A_Err{return 0;};
    fn.AEIO_SetOutputFile=[](Data*,Spec,const A_UTF16Char*)->A_Err{return AEIO_Err_USE_DFLT_CALLBACK;};
    fn.AEIO_GetDepths=[](Data*,Spec,AEIO_SupportedDepthFlags* which)->A_Err{
        if(which)*which=AEIO_SupportedDepthFlags_DEPTH_24;
        return 0;
    };
    fn.AEIO_GetSizes=[](Data*,Spec,A_u_longlong*,A_u_longlong*)->A_Err{return AEIO_Err_USE_DFLT_CALLBACK;};
    fn.AEIO_GetOutputSuffix=[](Data*,Spec,A_char*)->A_Err{return AEIO_Err_USE_DFLT_CALLBACK;};
    fn.AEIO_WriteLabels=[](Data*,Spec,AEIO_LabelFlags* written)->A_Err{if(written)*written=0;return 0;};
    fn.AEIO_Flush=[](Data*,Spec)->A_Err{return 0;};
    fn.AEIO_Idle=[](Data*,AEIO_ModuleSignature,AEIO_IdleFlags*)->A_Err{return 0;};
    fn.AEIO_StartAdding=[](Data* d,Spec s,A_long flags)->A_Err{return startMovie(d,s,flags,false);};
    fn.AEIO_AddFrame=frame;
    fn.AEIO_AddSoundChunk=sound;
    fn.AEIO_EndAdding=end;
    return fn;
}
}
extern "C" __attribute__((visibility("default"))) A_Err EntryPointFunc(SPBasicSuite* basic,A_long,A_long,AEGP_PluginID id,AEGP_GlobalRefcon* global){
    try {
        if(!basic || !global)return AEIO_Err_INITIALIZE_FAILED;
        *global=nullptr;
        Suite<AEGP_RegisterSuite5> registration(basic,kAEGPRegisterSuite,kAEGPRegisterSuiteVersion5);
        AEIO_ModuleInfo info{};
        chars(info.name,"Blood H.264");
        info.sig=0x42654156; // BeAV
        info.flags=AEIO_MFlag_OUTPUT|AEIO_MFlag_VIDEO|AEIO_MFlag_AUDIO|AEIO_MFlag_FILE|AEIO_MFlag_NO_OPTIONS;
        info.max_width=8192;info.max_height=8192;
        info.create_kind.type=0x4d504734; // MPG4
        info.create_kind.creator=0x42654156;
        info.create_ext.pad='.';
        memcpy(info.create_ext.extension,"mp4",3);
        const auto functions=callbacks();
        auto err=registration->AEGP_RegisterDeathHook(id,stop,nullptr);
        if(!err)err=registration->AEGP_RegisterIO(id,nullptr,&info,&functions);
        // A separate format is a deliberate choice per output. Existing
        // queue items keep the local AAC writer and never launch an app.
        if(!err){
            auto sound=functions;
            chars(info.name,"Blood H.264 + Adobe AAC");
            info.sig=0x42654153; // BeAS
            info.create_kind.creator=info.sig;
            sound.AEIO_StartAdding=[](Data* d,Spec s,A_long flags)->A_Err{return startMovie(d,s,flags,true);};
            sound.AEIO_GetOutputInfo=[](Data*,Spec,AEIO_Verbiage* t)->A_Err{
                if(t){
                    *t={};
                    chars(t->name,"Blood H.264 + Adobe AAC");
                    chars(t->type,"H.264 Main, MP4");
                    chars(t->sub_type,"Rec. 709, 15 Mbps VBR, stereo AAC via Media Encoder 2027");
                }
                return 0;
            };
            err=registration->AEGP_RegisterIO(id,nullptr,&info,&sound);
        }
        trace("Registered AEIO %d, status %d.",int(id),int(err));
        return err;
    }catch(...){return AEIO_Err_INITIALIZE_FAILED;}
}
static_assert(std::is_same<decltype(&EntryPointFunc),AEGP_PluginInitFunc>::value,"Unexpected AEGP entry ABI");
