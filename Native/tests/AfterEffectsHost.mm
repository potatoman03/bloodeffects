// Minimal, local AEIO host double. No Adobe process or project is opened.
// Load the exact bundle binary and negotiate its callbacks via the SDK ABI.
#import <Foundation/Foundation.h>
#include <AEConfig.h>
#include <AE_GeneralPlug.h>
#include <AE_IO.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>
#include <sys/stat.h>
namespace {
using Spec=AEIO_OutSpecH;
using Handle=AEGP_MemHandle;
constexpr AEGP_PluginID idNo=42;
SPBasicSuite basic{};
AEGP_RegisterSuite5 reg{};
AEGP_IOOutSuite6 io{};
AEGP_MemorySuite1 memory{};
AEGP_OutputModuleSuite4 mod{};
AEIO_BasicData host{};
AEIO_ModuleInfo meta{};
AEIO_FunctionBlock4 fn{}, adobeFn{};
AEGP_DeathHook shutdownHook=nullptr;
struct Allocation { std::vector<unsigned char> bytes; bool locked=false; };
std::map<Handle,Allocation*> allocated;
int refs=0, errors=0;
struct Request {
    std::string path;
    void *options=nullptr;
    int w=640,h=360,n=60,fps=30,scale=1,hz=48000,channels=2,size=2;
    int durationTicks=0,soundCorrection=0;
    bool extra=false;
    bool reserved=false, video=true, detached=false;
    explicit Request(const std::string& path):path(path){}
    Spec spec(){return reinterpret_cast<Spec>(this);}
};
Request& job(Spec o){return *reinterpret_cast<Request*>(o);}
bool exists(const std::string& path){struct stat st{};return !lstat(path.c_str(),&st);}
void suites(){
    basic.AcquireSuite=[](const char* name,int32 version,const void** p)->SPErr{
        *p=nullptr;
        if(!strcmp(name,kAEGPRegisterSuite)&&version==kAEGPRegisterSuiteVersion5)*p=&reg;
        if(!strcmp(name,kAEGPMemorySuite)&&version==kAEGPMemorySuiteVersion1)*p=&memory;
        if(!strcmp(name,kAEGPIOOutSuite)&&version==kAEGPIOOutSuiteVersion6)*p=&io;
        if(!strcmp(name,kAEGPOutputModuleSuite)&&version==kAEGPOutputModuleSuiteVersion4)*p=&mod;
        if(!*p)return 1;
        ++refs;return 0;
    };
    basic.ReleaseSuite=[](const char*,int32)->SPErr{assert(refs>0);--refs;return 0;};
    host.msg_func=[](A_Err e,const A_char* why){assert(e && why && why[0]);errors++;};
    host.pica_basicP=&basic;
    host.aegp_plug_id=idNo;
    reg.AEGP_RegisterDeathHook=[](AEGP_PluginID id,AEGP_DeathHook cb,AEGP_DeathRefcon ref)->A_Err{
        assert(id==idNo && cb && !ref);shutdownHook=cb;return 0;
    };
    reg.AEGP_RegisterIO=[](AEGP_PluginID id,AEGP_IORefcon ref,const AEIO_ModuleInfo* m,const AEIO_FunctionBlock4* callbacks)->A_Err{
        assert(id==idNo && !ref && m && callbacks && shutdownHook);
        if(m->sig==0x42654153){
            assert(fn.AEIO_StartAdding && !strcmp(m->name,"Blood H.264 + Adobe AAC"));
            adobeFn=*callbacks;
        }else{assert(m->sig==0x42654156);meta=*m;fn=*callbacks;}
        return 0;
    };
    memory.AEGP_NewMemHandle=[](AEGP_PluginID id,const A_char*,AEGP_MemSize bytes,AEGP_MemFlag,Handle* out)->A_Err{
        assert(id==idNo && bytes<131072 && bytes>0);
        auto a=new Allocation;a->bytes.resize(bytes);*out=reinterpret_cast<Handle>(a);allocated[*out]=a;return 0;
    };
    memory.AEGP_FreeMemHandle=[](Handle h)->A_Err{
        auto a=allocated.at(h);assert(!a->locked);delete a;allocated.erase(h);return 0;
    };
    memory.AEGP_LockMemHandle=[](Handle h,void** p)->A_Err{
        auto a=allocated.at(h);assert(!a->locked);a->locked=true;*p=a->bytes.data();return 0;
    };
    memory.AEGP_UnlockMemHandle=[](Handle h)->A_Err{
        auto a=allocated.at(h);assert(a->locked);a->locked=false;return 0;
    };
    memory.AEGP_GetMemHandleSize=[](Handle h,AEGP_MemSize* bytes)->A_Err{*bytes=allocated.at(h)->bytes.size();return 0;};
    io.AEGP_SetOutSpecOptionsHandle=[](Spec s,void* p,void** previous)->A_Err{*previous=job(s).options;job(s).options=p;return 0;};
    io.AEGP_GetOutSpecFilePath=[](Spec s,Handle* out,A_Boolean* reserved)->A_Err{
        *reserved=job(s).reserved;
        NSString* path=[NSString stringWithUTF8String:job(s).path.c_str()];
        memory.AEGP_NewMemHandle(idNo,"File",2*(path.length+1),AEGP_MemFlag_CLEAR,out);
        [path getCharacters:reinterpret_cast<unichar*>(allocated.at(*out)->bytes.data()) range:NSMakeRange(0,path.length)];
        return 0;
    };
    io.AEGP_GetOutSpecDimensions=[](Spec s,A_long* w,A_long* h)->A_Err{*w=job(s).w;*h=job(s).h;return 0;};
    io.AEGP_GetOutSpecDuration=[](Spec s,A_Time* time)->A_Err{auto& j=job(s);
        time->value=j.durationTicks?j.durationTicks:j.n*j.scale;
        time->scale=j.durationTicks?30720:j.fps;return 0;};
    io.AEGP_GetOutSpecStartTime=[](Spec,A_Time* time)->A_Err{time->value=5;time->scale=1;return 0;};
    io.AEGP_GetOutSpecFPS=[](Spec s,A_Fixed* rate)->A_Err{*rate=std::llround(65536.*job(s).fps/job(s).scale);return 0;};
    io.AEGP_GetOutSpecOutputModule=[](Spec s,AEGP_RQItemRefH* rq,AEGP_OutputModuleRefH* om)->A_Err{
        if(job(s).detached) return 1;
        *rq=reinterpret_cast<AEGP_RQItemRefH>(s);*om=reinterpret_cast<AEGP_OutputModuleRefH>(s);return 0;
    };
    mod.AEGP_GetEnabledOutputs=[](AEGP_RQItemRefH rq,AEGP_OutputModuleRefH om,AEGP_OutputTypes* out)->A_Err{
        assert(reinterpret_cast<void*>(rq)==reinterpret_cast<void*>(om));auto& j=job(reinterpret_cast<Spec>(om));
        *out=(j.video?AEGP_OutputType_VIDEO:0)|(j.channels?AEGP_OutputType_AUDIO:0);return 0;
    };
    io.AEGP_GetOutSpecSoundRate=[](Spec s,A_FpLong* hz)->A_Err{*hz=job(s).hz;return 0;};
    io.AEGP_GetOutSpecSoundChannels=[](Spec s,AEIO_SndChannels* c)->A_Err{*c=job(s).channels;return 0;};
    io.AEGP_GetOutSpecSoundSampleSize=[](Spec s,AEIO_SndSampleSize* n)->A_Err{*n=job(s).size;return 0;};
    io.AEGP_GetOutSpecSoundEncoding=[](Spec s,AEIO_SndEncoding* c)->A_Err{
        *c=job(s).size==4?AEIO_E_SIGNED_FLOAT:job(s).size==1?AEIO_E_UNSIGNED_PCM:AEIO_E_SIGNED_PCM;return 0;
    };
}
void settings(Request& j){
    Spec out=j.spec();
    A_Boolean seen=1;
    assert(!fn.AEIO_InitOutputSpec(&host,out,&seen) && !seen && j.options);
    assert(!fn.AEIO_InitOutputSpec(&host,out,&seen) && allocated.size()==1);
    AEIO_Handle flat=nullptr;
    assert(!fn.AEIO_GetFlatOutputOptions(&host,out,&flat) && flat && flat!=j.options);
    assert(!fn.AEIO_DisposeOutputOptions(&host,flat));
    AEIO_Verbiage info{};
    assert(!fn.AEIO_GetOutputInfo(&host,out,&info) && !strcmp(info.name,fn.AEIO_StartAdding==adobeFn.AEIO_StartAdding?"Blood H.264 + Adobe AAC":"Blood H.264"));
    AEIO_SupportedDepthFlags supported=0;
    assert(!fn.AEIO_GetDepths(&host,out,&supported) && supported==AEIO_SupportedDepthFlags_DEPTH_24);
    assert(!fn.AEIO_DisposeOutputOptions(&host,j.options)); j.options=nullptr;
    assert(allocated.empty() && !refs);
}
struct Pixels {
    std::vector<unsigned char> data;
    PF_EffectWorld world{};
    explicit Pixels(const Request& j):data((j.w*4+64)*j.h){
        world.width=j.w;world.height=j.h;world.rowbytes=j.w*4+64;
        world.data=reinterpret_cast<PF_PixelPtr>(data.data());
        for(int y=0;y<j.h;y++)for(int x=0;x<j.w;x++){
            auto p=data.data()+y*world.rowbytes+x*4;
            p[0]=255; p[1]=y<j.h/2?245:15; p[2]=x<j.w/2?28:224; p[3]=y<j.h/2?15:245;
        }
    }
    void set(int number){
        for(int y=world.height/2-20;y<world.height/2+20;y++)for(int bit=0;bit<10;bit++)
            memset(data.data()+y*world.rowbytes+world.width/10*bit*4,(number>>bit)&1?255:0,world.width/10*4);
    }
};
void render(Request& j,int repeat=1){
    auto out=j.spec();
    settings(j);
    assert(!exists(j.path) && !fn.AEIO_StartAdding(&host,out,0));
    Pixels px(j);
    int cursor=0;
    for(int i=0;i<j.n;i+=repeat){
        px.set(i);
        int count=std::min(repeat,j.n-i);
        assert(!fn.AEIO_AddFrame(&host,out,120+i,repeat==1?j.n:count,&px.world,nullptr,false,nullptr));
        int end=std::llround(double(i+count)*j.scale*j.hz/j.fps);
        if(i+count==j.n)end+=j.soundCorrection;
        while(j.channels && cursor<end){
            int n=std::min(1237,end-cursor);
            std::vector<float> f(n*j.channels);std::vector<int16_t> s(f.size());std::vector<uint8_t> b(f.size());
            for(int k=0;k<n;k++) {
                int t=(cursor+k)%j.hz;
                f[k*j.channels]=t<j.hz/20?.4f:0.f;
                if(j.channels==2)f[k*2+1]=t>=j.hz/2&&t<j.hz*11/20?-.3f:0.f;
            }
            for(size_t k=0;k<f.size();k++){s[k]=f[k]*32767;b[k]=128+f[k]*127;}
            const void* src=j.size==1?(void*)b.data():j.size==2?(void*)s.data():(void*)f.data();
            A_Time time{};time.value=5*j.hz+cursor;time.scale=j.hz;
            assert(!fn.AEIO_AddSoundChunk(&host,out,&time,n,src));
            cursor+=n;
        }
    }
    if(j.extra){
        px.set(j.n);
        assert(!fn.AEIO_AddFrame(&host,out,120+j.n,1,&px.world,nullptr,false,nullptr));
    }
    assert(!exists(j.path));
    assert(!fn.AEIO_EndAdding(&host,out,0) && exists(j.path));
    assert(!fn.AEIO_EndAdding(&host,out,0) && !refs && allocated.empty());
}
void errorsAndCancellation(Request& j){
    auto out=j.spec();Pixels px(j);
    auto reject=[&]{
        assert(fn.AEIO_StartAdding(&host,out,0) && !exists(j.path));
        assert(!refs && allocated.empty());
    };
    j.reserved=true;reject();j.reserved=false;
    j.video=false;reject();j.video=true;
    j.w--;reject();j.w++;
    j.size=3;reject();j.size=2;
    j.channels=6;reject();j.channels=2;
    j.hz=22050;reject();j.hz=48000;
    for(int scenario=0;scenario<7;scenario++){
        assert(!fn.AEIO_StartAdding(&host,out,0));
        auto add=[&](int i,AEIO_InterruptFuncs* irq=nullptr,bool compressed=false){
            return fn.AEIO_AddFrame(&host,out,i,j.n,&px.world,nullptr,compressed,irq);
        };
        if(scenario==0){
            AEIO_InterruptFuncs abort{};abort.abort0=[](void*)->A_Err{return 1;};
            assert(add(0,&abort)==AEIO_Err_USER_CANCEL);
            assert(add(1)==AEIO_Err_USER_CANCEL);
        }else if(scenario==1){
            assert(!add(0));assert(add(2));
        }else if(scenario==2){
            assert(add(0,nullptr,true));
        }else if(scenario==3){
            std::array<short,1600*2> audio{};
            A_Time t{0,48000};
            assert(!fn.AEIO_AddSoundChunk(&host,out,&t,1600,audio.data()));
            t.value=1601;assert(fn.AEIO_AddSoundChunk(&host,out,&t,1600,audio.data()));
        }else if(scenario==4){
            assert(!add(0));
        }else if(scenario==5){
            int stride=px.world.rowbytes;px.world.rowbytes=4;assert(add(0));px.world.rowbytes=stride;
        }else{
            assert(!add(0));assert(!shutdownHook(nullptr,nullptr));
        }
        auto rc=fn.AEIO_EndAdding(&host,out,0);
        if(scenario==4)assert(rc);
        assert(!exists(j.path) && !refs && allocated.empty());
        assert(add(1));
    }
    std::ofstream(j.path)<<"Keep existing file";
    assert(fn.AEIO_StartAdding(&host,out,0));
    std::string test;std::getline(std::ifstream(j.path),test);assert(test=="Keep existing file");
}
}
int main(int argc,char** argv){
    @autoreleasepool{
        assert(argc==3);
        void* bundle=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);
        if(!bundle){std::cerr<<dlerror()<<"\n";return 1;}
        auto entry=reinterpret_cast<AEGP_PluginInitFunc>(dlsym(bundle,"EntryPointFunc"));
        assert(entry);suites();
        AEGP_GlobalRefcon context=nullptr;
        assert(entry(nullptr,0,0,idNo,&context));
        assert(!entry(&basic,0,0,idNo,&context));
        assert(adobeFn.AEIO_StartAdding && adobeFn.AEIO_StartAdding!=fn.AEIO_StartAdding);
        assert(!refs && fn.AEIO_InitOutputSpec && fn.AEIO_EndAdding && fn.AEIO_AddSoundChunk);
        assert(!strcmp(meta.name,"Blood H.264") && (meta.flags&AEIO_MFlag_OUTPUT) && !(meta.flags&AEIO_MFlag_INPUT));
        std::string folder=argv[2];folder+="/";
        Request stereo(folder+"AE Output 音.mp4");render(stereo);
        Request mono(folder+"AE Fractional.mp4");mono.n=91;mono.fps=30000;mono.scale=1001;mono.channels=1;mono.hz=44100;mono.size=4;render(mono,2);
        Request silent(folder+"AE No Sound.mp4");silent.detached=true;silent.channels=0;silent.n=10;silent.fps=25;render(silent);
        Request pcm8(folder+"AE Byte.mp4");pcm8.size=1;pcm8.fps=24;pcm8.n=48;render(pcm8);
        Request large(folder+"AE UHD.mp4");large.detached=true;large.w=3840;large.h=2160;large.n=12;render(large);
        Request partial(folder+"AE Partial.mp4");partial.n=71;partial.fps=24000;partial.scale=1001;
        partial.detached=partial.extra=true;partial.durationTicks=90971;partial.soundCorrection=1;render(partial);
        Request rounded(folder+"AE Rounded.mp4");rounded.n=91;rounded.fps=30000;rounded.scale=1001;
        rounded.detached=true;rounded.durationTicks=93277;rounded.soundCorrection=-1;render(rounded);
        Request exact(folder+"AE Rounded Exact.mp4");exact.n=71;exact.fps=24000;exact.scale=1001;
        exact.detached=true;exact.durationTicks=90971;render(exact);
        assert(errors==0);
        auto localFn=fn;
        fn=adobeFn;
        Request noMix(folder+"AE Adobe Silent.mp4");noMix.channels=0;noMix.n=12;noMix.detached=true;
        render(noMix);
        if(std::getenv("BLOOD_TEST_MEDIA_ENCODER")){
            Request integration(folder+"AE Adobe AAC.mp4");integration.detached=true;
            render(integration);
            Request timing(folder+"AE Adobe Fractional.mp4");timing.n=91;timing.fps=30000;timing.scale=1001;
            timing.size=4;timing.detached=true;render(timing);
        }
        Request incompatible(folder+"AE Adobe Mono.mp4");incompatible.channels=1;
        assert(fn.AEIO_StartAdding(&host,incompatible.spec(),0) && !exists(incompatible.path));
        fn=localFn;
        Request invalid(folder+"Existing.mp4");errorsAndCancellation(invalid);
        assert(!shutdownHook(nullptr,nullptr) && !refs && allocated.empty() && errors>0);
        std::cout<<"AEIO callback, resource, timing, reservation, collision and interruption checks passed.\n";
        // Do not unload Objective-C code while autorelease pools can still hold references.
    }
}
