#include "Fresh.hpp"
#import <Accelerate/Accelerate.h>
#include "MatchRGB.hpp"
#include <sys/mman.h>
#include <sys/socket.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace blood {
namespace {
using Clock=std::chrono::steady_clock;
uint32_t big(const uint8_t *p){
    return uint32_t(p[0])<<24|uint32_t(p[1])<<16|uint32_t(p[2])<<8|uint32_t(p[3]);
}
std::string resource(){
    // Resolve the code image itself. Never search PATH or launch a program
    // named by the project, sequence, document, output or plugin preference.
    static int marker;
    Dl_info image{};
    char path[PATH_MAX];
    if(!dladdr(&marker,&image) || !image.dli_fname || !realpath(image.dli_fname,path))return {};
    std::string executable(path);
    const std::string suffix="/Contents/MacOS/Blood Render H.264";
    if(executable.size()<=suffix.size() ||
       executable.compare(executable.size()-suffix.size(),suffix.size(),suffix)!=0)return {};
    auto result=executable.substr(0,executable.size()-suffix.size())+"/Contents/Resources/bin/blood-encoder";
    struct stat st{};
    if(lstat(result.c_str(),&st) || !S_ISREG(st.st_mode) || !(st.st_mode&S_IXUSR) || (st.st_mode&S_IWOTH))return {};
    return result;
}
struct Descriptor {
    int n=-1;
    ~Descriptor(){if(n>=0)close(n);}
};
template<class T> struct Releaser {
    T ref=nullptr;
    ~Releaser(){if(ref)CFRelease(ref);}
};
}
struct Fresh::Impl {
    pid_t child=-1;
    Descriptor channel;
    Plan params{};
    std::function<void()> beat;
    std::string message;
    bool matched=false,rendered=false;
    // 'input' is a second, silent Blood clock for pictures that have been
    // supplied but may still be in flight. The MP4 clock advances only on
    // an acknowledged packet. It owns the mix and the final duration.
    Plan input{};
    static constexpr int slots=3;
    uint8_t *surfaces=nullptr;
    size_t pitch=0,bytes=0;
    bool allocate(Descriptor& memory){
        input=params;
        input.channels=input.sample_rate=0;
        if(be_stream_start(&input)!=1 || benc_last_trap_code())
            return fail("Invalid shape for a parallel sequence render.");
        pitch=(size_t(input.width)+63)&~size_t(63);
        bytes=pitch*input.height*3/2;
        char name[32];
        std::snprintf(name,sizeof(name),"/blood.%08x%08x",arc4random(),arc4random());
        memory.n=shm_open(name,O_CREAT|O_EXCL|O_RDWR,0600);
        if(memory.n<0)return fail("Cannot reserve a private shared image buffer.");
        if(shm_unlink(name) || memory.n<=2 || fcntl(memory.n,F_SETFD,FD_CLOEXEC) ||
            ftruncate(memory.n,off_t(bytes*slots)))return fail("Cannot size the shared image buffers.");
        void *ref=mmap(nullptr,bytes*slots,PROT_READ|PROT_WRITE,MAP_SHARED,memory.n,0);
        if(ref==MAP_FAILED)return fail("Cannot map the shared image buffers.");
        surfaces=static_cast<uint8_t*>(ref);
        return true;
    }
    int64_t received=0;
    CMVideoFormatDescriptionRef description=nullptr;
    bool fail(const std::string& s){if(message.empty())message=s;return false;}
    void endPipe(){
        if(channel.n>=0){close(channel.n);channel.n=-1;}
    }
    int status(){
        if(child<=0)return -1;
        int code=0;
        pid_t n=waitpid(child,&code,WNOHANG);
        if(n==0 || (n<0 && errno==EINTR))return 1;
        child=-1;
        return n>0 && WIFEXITED(code) && WEXITSTATUS(code)==0?0:-1;
    }
    ~Impl(){
        endPipe();
        if(child>0 && status()==1){
            kill(child,SIGTERM);
            for(int i=0;i<120 && child>0;i++){
                if(status()!=1)break;
                usleep(10000);
            }
            // Only this export's private child can be reaped here.
            if(child>0 && status()==1){
                kill(child,SIGKILL);
                int ignored;
                while(waitpid(child,&ignored,0)<0 && errno==EINTR){}
            }
        }
        if(surfaces)munmap(surfaces,bytes*slots);
        if(description)CFRelease(description);
    }
    bool launch(const std::string& source,const std::string& ranges,const std::vector<std::string>& chain={}){
        auto path=resource();
        if(path.empty())return fail("Install the complete Blood Render H.264 bundle, including the fresh export helper.");
        if(!rendered && (source.empty() || source[0]!='/' || source.size()>8192 || ranges.empty() || ranges.size()>48000 ||
           ranges.find_first_not_of("0123456789:,")!=std::string::npos))return fail("Invalid source for a parallel export.");
        if(!chain.empty()){
            if(rendered || chain.size()<4 || chain.size()>512 || chain.size()%2)
                return fail("Invalid number of source groups.");
            size_t total=0;
            for(size_t i=0;i<chain.size();i+=2){
                const auto& file=chain[i];
                const auto& list=chain[i+1];
                if(file.empty() || file[0]!='/' || file.size()>8192 || file.find('\0')!=std::string::npos ||
                   list.empty() || list.size()>48000 || list.find_first_not_of("0123456789:,")!=std::string::npos)
                    return fail("Invalid source group.");
                total+=file.size()+list.size()+2;
                if(total>96*1024)return fail("Too many long source names. Use Render for this edit.");
            }
        }
        int ends[2];
        Descriptor images;
        if(rendered && !allocate(images))return false;
        if(rendered ? socketpair(AF_UNIX,SOCK_STREAM,0,ends) : pipe(ends))
            return fail("Unable to create the native video channel.");
        channel.n=ends[0];Descriptor writer{ends[1]};
        int on=1;
        if(rendered && setsockopt(channel.n,SOL_SOCKET,SO_NOSIGPIPE,&on,sizeof(on)))
            return fail("Cannot isolate the Premiere writer.");
        if(ends[0]<=2 || ends[1]<=2 || fcntl(ends[0],F_SETFD,FD_CLOEXEC) || fcntl(ends[1],F_SETFD,FD_CLOEXEC))
            return fail("Unable to isolate the video pipe.");
        posix_spawn_file_actions_t actions;
        if(posix_spawn_file_actions_init(&actions))return fail("Cannot prepare the export helper.");
        struct Actions{posix_spawn_file_actions_t *a;~Actions(){posix_spawn_file_actions_destroy(a);}} a{&actions};
        posix_spawnattr_t attr;
        if(posix_spawnattr_init(&attr))return fail("Cannot prepare an isolated worker.");
        struct Attributes{posix_spawnattr_t *a;~Attributes(){posix_spawnattr_destroy(a);}} att{&attr};
        bool trace=std::getenv("BLOOD_PLUGIN_TRACE")!=nullptr;
        if(posix_spawnattr_setflags(&attr,POSIX_SPAWN_CLOEXEC_DEFAULT) ||
           (rendered ? posix_spawn_file_actions_adddup2(&actions,images.n,STDIN_FILENO) :
                       posix_spawn_file_actions_addopen(&actions,STDIN_FILENO,"/dev/null",O_RDONLY,0)) ||
           posix_spawn_file_actions_adddup2(&actions,writer.n,STDOUT_FILENO) ||
           (trace?posix_spawn_file_actions_addinherit_np(&actions,STDERR_FILENO):
                  posix_spawn_file_actions_addopen(&actions,STDERR_FILENO,"/dev/null",O_WRONLY,0)))
            return fail("Cannot initialize the video channel.");
        auto rate=std::to_string(params.mbps);
        const char *argv[]={path.c_str(),matched?"--premiere-match":"--premiere-video",source.c_str(),rate.c_str(),ranges.c_str(),nullptr};
        std::vector<const char*> multi;
        if(!chain.empty()){
            multi={path.c_str(),"--premiere-chain",matched?"h264+pr320":"h264+parallel192","-",rate.c_str()};
            for(const auto& value:chain)multi.push_back(value.c_str());
            multi.push_back(nullptr);
        }
        auto width=std::to_string(params.width),height=std::to_string(params.height);
        auto fps=std::to_string(params.fps),scale=std::to_string(params.scale),count=std::to_string(params.frames);
        const char *renderArgs[]={path.c_str(),"--premiere-frames",width.c_str(),height.c_str(),
                                  fps.c_str(),scale.c_str(),count.c_str(),rate.c_str(),nullptr};
        const char *environment[]={"PATH=/usr/bin:/bin","BLOOD_UNCACHED_IO=1",nullptr};
        pid_t pid=-1;
        if(posix_spawn(&pid,path.c_str(),&actions,&attr,const_cast<char **>(rendered?renderArgs:multi.empty()?argv:multi.data()),const_cast<char **>(environment)) || pid<=0)
            return fail("Cannot start the Blood worker. Check its signature and FFmpeg installation.");
        child=pid;
        return true;
    }
    bool readAll(uint8_t *p,size_t left){
        auto last=Clock::now();
        while(left){
            pollfd f{channel.n,POLLIN,0};
            int rc=poll(&f,1,100);
            if(rc<0 && errno==EINTR)continue;
            if(rc<0 || (f.revents&(POLLERR|POLLNVAL)))return fail("The video transport failed.");
            if(!rc){
                if(beat)beat();
                if(Clock::now()-last>std::chrono::seconds(60))return fail("The H.264 worker stopped responding.");
                continue;
            }
            auto n=read(channel.n,p,left);
            if(n<0 && errno==EINTR)continue;
            if(n<=0)return fail(rendered?"The parallel render stopped before all pictures arrived.":"Fresh export stopped. Check for unsupported source video or a changed file. Try the standard route.");
            p+=n;left-=size_t(n);last=Clock::now();
        }
        return true;
    }
    bool header(){
        uint8_t h[32];
        if(!readAll(h,sizeof h))return false;
        if(std::memcmp(h,matched?"BAV2":"BAV1",4) || big(h+4)!=params.width || big(h+8)!=params.height ||
           big(h+12)!=params.fps || big(h+16)!=params.scale || big(h+20)!=params.frames || big(h+24)!=params.mbps)
            return fail("The fresh output does not match the sequence.");
        size_t n=big(h+28);
        if(n<12 || n>131072)return fail("Invalid H.264 video configuration.");
        std::vector<uint8_t> c(n);
        if(!readAll(c.data(),n))return false;
        size_t s=size_t(c[6])*256+c[7];
        if(c[0]!=1 || c[1]!=77 || c[4]!=255 || c[5]!=225 || !s || s>n-11 ||
           (c[8]&31)!=7 || c[s+8]!=1)return fail("Unexpected fresh H.264 profile.");
        size_t t=size_t(c[s+9])*256+c[s+10];
        if(!t || s+t+11!=n || (c[s+11]&31)!=8)return fail("Invalid fresh H.264 parameter sets.");
        const uint8_t *sets[]={c.data()+8,c.data()+s+11};
        size_t lens[]={s,t};
        if(CMVideoFormatDescriptionCreateFromH264ParameterSets(nullptr,2,sets,lens,4,&description) || !description)
            return fail("Apple could not read the fresh H.264 format.");
        auto dimensions=CMVideoFormatDescriptionGetDimensions(description);
        if(dimensions.width!=params.width || dimensions.height!=params.height)
            return fail("The AVC header has the wrong dimensions.");
        return true;
    }
    bool sendIndex(uint32_t index){
        uint8_t b[4]={uint8_t(index>>24),uint8_t(index>>16),uint8_t(index>>8),uint8_t(index)};
        for(size_t off=0;off<4;){
            auto n=send(channel.n,b+off,4-off,0);
            if(n<0 && errno==EINTR)continue;
            if(n<=0)return fail("The parallel encoder stopped reading frames.");
            off+=size_t(n);
        }
        return true;
    }
    bool submit(Movie& writer,const Planar *yuv,const void *rgb,int64_t stride,Layout layout,int64_t count){
        const int64_t first=input.next_picture;
        if(!rendered || !surfaces || count<1 || count>4 || (yuv==nullptr)==(rgb==nullptr))
            return fail("Invalid host image request.");
        if(yuv){
            if(!yuv->advance(input,first,count))
                return fail("Missing render plane or invalid pitch.");
        }else if(stride<4*input.width || stride>1048576 ||
                 be_stream_video(&input,first,count,stride,stride*input.height)!=1 || benc_last_trap_code())
            return fail("Invalid RGB render stride.");
        const size_t w=input.width,h=input.height;
        for(int64_t i=first;i<input.next_picture;i++){
            // An AVC packet acknowledges consumption of exactly one index.
            if(i-received>=slots && !next(writer,received==0))return false;
            auto *y=surfaces+(i%slots)*bytes,*uv=y+pitch*h;
            if(i!=first)std::memcpy(y,surfaces+((i-1)%slots)*bytes,bytes);
            else if(yuv){
                if(!packNV12(*yuv,y,uv,w,h,pitch,pitch))return fail("Cannot pack Premiere YUV planes.");
            }else renderRGB(static_cast<const uint8_t*>(rgb),stride,layout,
                           vImage_Buffer{y,h,w,pitch},vImage_Buffer{uv,h/2,w/2,pitch});
            if(!sendIndex(uint32_t(i)))return false;
        }
        return true;
    }
    bool next(Movie& writer,bool first){
        uint8_t h[12];
        if(!readAll(h,sizeof h))return false;
        size_t n=big(h+8);uint32_t sync=big(h+4);
        if(received>=params.frames || big(h)>=params.frames || (!matched && big(h)!=received) ||
           sync>1 || n<5 || n>(32u<<20) || ((matched ? received==0 : first) && !sync))
            return fail("Unexpected timing, size or keyframe on the native video channel.");
        Releaser<CMBlockBufferRef> bytes;
        if(CMBlockBufferCreateWithMemoryBlock(nullptr,nullptr,n,nullptr,nullptr,0,n,kCMBlockBufferAssureMemoryNowFlag,&bytes.ref))
            return fail("Unable to allocate a compressed H.264 picture.");
        char *raw=nullptr;size_t contiguous=0;
        if(CMBlockBufferGetDataPointer(bytes.ref,0,&contiguous,nullptr,&raw) || !raw || contiguous!=n)
            return fail("Unexpected compressed buffer layout.");
        auto p=reinterpret_cast<uint8_t *>(raw);
        if(!readAll(p,n))return false;
        bool picture=false;
        for(size_t at=0;at<n;){
            if(n-at<5)return fail("Incomplete AVC picture.");
            size_t len=big(p+at);
            if(!len || len>n-at-4 || p[at+4]&0x80)return fail("Invalid AVC unit.");
            int type=p[at+4]&31;
            if(type==1 || type==5){
                if((type==5)!=bool(sync))return fail("The AVC sync flags disagree.");
                picture=true;
            }else if(type!=6 && type!=9 && type!=12)return fail("The video configuration changed midstream.");
            at+=len+4;
        }
        if(!picture)return fail("No compressed picture.");
        Releaser<CMSampleBufferRef> sample;
        CMTime stamp=CMTimeMake(int64_t(big(h))*params.scale,int32_t(params.fps));
        int64_t lead=matched ? (params.frames>2 ? 2 : params.frames-1) : 0;
        CMTime dts=CMTimeMake((received-lead)*params.scale,int32_t(params.fps));
        CMSampleTimingInfo timing{CMTimeMake(params.scale,int32_t(params.fps)),stamp,dts};
        if(CMSampleBufferCreateReady(nullptr,bytes.ref,description,1,1,&timing,1,&n,&sample.ref))
            return fail("Could not prepare a fresh H.264 sample.");
        CFArrayRef tags=CMSampleBufferGetSampleAttachmentsArray(sample.ref,true);
        if(!tags || CFArrayGetCount(tags)!=1)return fail("Missing picture flags.");
        auto dict=(CFMutableDictionaryRef)CFArrayGetValueAtIndex(tags,0);
        CFDictionarySetValue(dict,kCMSampleAttachmentKey_NotSync,sync?kCFBooleanFalse:kCFBooleanTrue);
        CFDictionarySetValue(dict,kCMSampleAttachmentKey_DependsOnOthers,sync?kCFBooleanFalse:kCFBooleanTrue);
        if(!writer.packet(sample.ref,received,big(h),1,first,sync,matched))return fail(writer.error());
        received++;
        return true;
    }
};
Fresh::Fresh():impl(std::make_unique<Impl>()){}
Fresh::~Fresh()=default;
bool Fresh::start(const std::string& source,const std::string& ranges,Plan plan,std::function<void()> heartbeat,bool match,
                  const std::vector<std::string>& chain){
    auto& s=*impl;
    s.matched=match;s.params=plan;s.beat=std::move(heartbeat);
    return s.launch(source,ranges,chain) && s.header();
}
bool Fresh::startFrames(Plan plan){
    auto& s=*impl;
    s.params=plan;s.rendered=true;
    return s.launch({},{}) && s.header();
}
bool Fresh::submit(Movie& writer,const Planar *planar,const void *rgb,int64_t stride,Layout layout,int64_t count){
    return impl->submit(writer,planar,rgb,stride,layout,count);
}
int64_t Fresh::submitted()const{return impl->input.next_picture;}
bool Fresh::drain(Movie& writer){
    auto& s=*impl;
    if(!s.rendered || s.input.next_picture!=s.params.frames ||
       be_stream_finish(&s.input)!=1 || benc_last_trap_code())return s.fail("Premiere supplied an incomplete sequence.");
    while(s.received<s.params.frames)if(!s.next(writer,s.received==0))return false;
    return finish();
}
CMVideoFormatDescriptionRef Fresh::format()const{return impl->description;}
const std::string& Fresh::error()const{return impl->message;}
bool Fresh::next(Movie& writer,bool first){return impl->next(writer,first);}
bool Fresh::finish(){
    auto& s=*impl;
    uint8_t trailer[12];
    if(!s.readAll(trailer,sizeof trailer))return false;
    if(big(trailer)!=s.params.frames || big(trailer+4)!=2 || big(trailer+8)!=0 || s.received!=s.params.frames)
        return s.fail("The video worker returned an incomplete movie.");
    s.endPipe();
    for(int i=0;i<200;i++){
        int r=s.status();
        if(!r)return true;
        if(r<0)return s.fail("The fresh encoder failed its completion checks.");
        if(i%10==0 && s.beat)s.beat();
        usleep(10000);
    }
    return s.fail("The fresh encoder did not shut down.");
}
}
