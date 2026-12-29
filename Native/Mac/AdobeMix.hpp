#pragma once
// Opt-in only. The video remains in AVAssetWriter. Write the host's mix
// once, then encode stereo AAC in a dedicated instance of Media Encoder.
// The parent owns the private directory and the exclusive final rename.
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <csignal>
#include <fcntl.h>
#include <dlfcn.h>
#include <limits.h>
#include <spawn.h>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace blood {
struct AdobeMix {
    int kbps=0;
    FILE* stream=nullptr;
    std::string pcm,output,script;
    ~AdobeMix(){clean();}
    void clean(){
        if(stream){fclose(stream);stream=nullptr;}
        if(!pcm.empty()){unlink(pcm.c_str());pcm.clear();}
        if(!output.empty()){unlink(output.c_str());output.clear();}
    }
    static std::string helper(){
        static int marker;
        Dl_info image{};
        char path[PATH_MAX];
        if(!dladdr(&marker,&image) || !image.dli_fname || !realpath(image.dli_fname,path))return {};
        const std::string full(path);
        const auto i=full.rfind("/Contents/MacOS/");
        if(i==std::string::npos)return {};
        auto suffix=full.substr(i);
        if(suffix!="/Contents/MacOS/Blood Output" && suffix!="/Contents/MacOS/Blood Render H.264")return {};
        auto bin=full.substr(0,i)+"/Contents/Resources/bin/";
        for(auto name:{"host-audio","blood-sound"}){
            struct stat s{};
            if(lstat((bin+name).c_str(),&s) || !S_ISREG(s.st_mode) || (s.st_mode&S_IWOTH))return {};
        }
        return bin+"host-audio";
    }
    bool begin(Movie& job,const std::string& folder,const Plan& p){
        if(!kbps || !p.channels){kbps=0;return true;}
        if((kbps!=192 && kbps!=320) || p.channels!=2 || p.sample_rate!=48000 ||
           p.total_samples<=0 || p.total_samples>(4294967295LL-128)/8)
            return job.fail("Adobe AAC requires 48 kHz stereo and a mix that fits a 32-bit WAV file.");
        script=helper();
        if(script.empty() || access("/opt/homebrew/bin/python3",X_OK) ||
           access("/opt/homebrew/bin/ffmpeg",X_OK) || access("/opt/homebrew/bin/ffprobe",X_OK) ||
           access("/Applications/Adobe Media Encoder 2027/Adobe Media Encoder 2027.app/Contents/MacOS/Adobe Media Encoder 2027",X_OK))
            return job.fail("Adobe AAC requires the complete plug-in, Media Encoder 2027, Homebrew Python 3 and FFmpeg. Use local AAC if unavailable.");
        auto dst=folder+"/mix.s32";
        int fd=open(dst.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
        if(fd<0)return job.fail("Cannot open a private stereo mix.");
        pcm=dst;
        stream=fdopen(fd,"wb");
        if(!stream){close(fd);return job.fail("Cannot write the stereo mix.");}
        return true;
    }
    bool put(Movie& job,const float* src,size_t n){
        if(!stream)return job.fail("The private stereo mix was closed.");
        int32_t buf[4096];
        while(n){
            size_t len=std::min(n,sizeof(buf)/sizeof(buf[0]));
            for(size_t i=0;i<len;i++){
                double v=src[i];
                if(!std::isfinite(v))return job.fail("Non-finite sample in the host mix.");
                buf[i]=int32_t(std::nearbyint(std::clamp(v*2147483648.0,-2147483648.0,2147483647.0)));
            }
            if(fwrite(buf,sizeof(buf[0]),len,stream)!=len)return job.fail("Could not save the host mix. Check free space.");
            src+=len;
            n-=len;
        }
        return true;
    }
    bool finish(Movie& job,const std::string& folder,const Plan& p){
        if(!stream)return job.fail("No host mix.");
        int rc=fclose(stream);stream=nullptr;
        if(rc)return job.fail("Cannot complete the private mix.");
        output=folder+"/joined.mp4";
        posix_spawn_file_actions_t actions;
        if(posix_spawn_file_actions_init(&actions))return job.fail("Cannot open an audio session.");
        struct Actions{posix_spawn_file_actions_t *a;~Actions(){posix_spawn_file_actions_destroy(a);}} a{&actions};
        posix_spawnattr_t attr;
        if(posix_spawnattr_init(&attr))return job.fail("Cannot isolate the audio session.");
        struct Attr{posix_spawnattr_t *a;~Attr(){posix_spawnattr_destroy(a);}} holder{&attr};
        bool trace=std::getenv("BLOOD_PLUGIN_TRACE")!=nullptr;
        if(posix_spawnattr_setflags(&attr,POSIX_SPAWN_CLOEXEC_DEFAULT) ||
           posix_spawn_file_actions_addopen(&actions,STDIN_FILENO,"/dev/null",O_RDONLY,0) ||
           posix_spawn_file_actions_addopen(&actions,STDOUT_FILENO,"/dev/null",O_WRONLY,0) ||
           (trace?posix_spawn_file_actions_addinherit_np(&actions,STDERR_FILENO):
                  posix_spawn_file_actions_addopen(&actions,STDERR_FILENO,"/dev/null",O_WRONLY,0)))
            return job.fail("Cannot prepare audio output.");
        const char* tool="/opt/homebrew/bin/python3";
        const auto rate=std::to_string(kbps),n=std::to_string(p.frames),fps=std::to_string(p.fps),
                   scale=std::to_string(p.scale),samples=std::to_string(p.total_samples);
        const char* args[]={tool,"-I","-B",script.c_str(),folder.c_str(),rate.c_str(),n.c_str(),fps.c_str(),scale.c_str(),samples.c_str(),nullptr};
        const char* env[]={"PATH=/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin",nullptr};
        pid_t pid=-1;
        if(posix_spawn(&pid,tool,&actions,&attr,const_cast<char**>(args),const_cast<char**>(env)) || pid<=0)
            return job.fail("Could not start the Adobe AAC helper.");
        // Each subprocess in the helper has an independent deadline. Wait
        // for it to exit before cleaning the two temporary tracks.
        int status=0;
        pid_t done;
        do{done=waitpid(pid,&status,0);}while(done<0 && errno==EINTR);
        struct stat s{};
        if(done!=pid || !WIFEXITED(status) || WEXITSTATUS(status)!=0 ||
           lstat(output.c_str(),&s) || !S_ISREG(s.st_mode) || s.st_size<64 || s.st_nlink!=1)
            return job.fail("Adobe AAC did not finish. Quit Media Encoder, check free space or use local AAC.");
        return true;
    }
};
}
