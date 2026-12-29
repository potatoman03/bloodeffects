#import <Foundation/Foundation.h>
#include "Movie.hpp"
#include <iostream>
#include <fstream>
#include <vector>
#include <string>
#include <cmath>
#include <sys/stat.h>
#include <unistd.h>
#include <thread>

using namespace blood;
namespace {
void must(bool ok,const Movie& m){
    if(!ok){ fprintf(stderr,"Frame %lld / sample %lld: %s\n",m.plan().next_picture,m.plan().next_sample,m.error().c_str()); exit(3); }
}
bool exists(const std::string& f){struct stat st;return !lstat(f.c_str(),&st);}
void render(const std::string& path, int w, int h, int frames, int fps, int step, int rate, int channels, Layout mode, PCM fmt, int repeat, int e=0){
    @autoreleasepool{
        Movie movie;
        Plan p{};
        p.width=w; p.height=h; p.frames=frames; p.fps=fps; p.scale=step;
        p.channels=channels; p.sample_rate=rate; p.mbps=(w<2000 ? 15 : 76);
        if(e==1){ must(!movie.start(path,p),movie); return; }
        must(movie.start(path,p),movie);
        int stride=w*4+64;
        std::vector<uint8_t> image(size_t(stride)*h);
        bool argb=mode==Layout::ARGB;
        bool flip=mode==Layout::InvertedBGRA;
        for(int y=0;y<h;y++){
            uint8_t* px=image.data()+size_t(stride)*(flip?h-1-y:y);
            for(int x=0;x<w;x++,px+=4){
                px[argb?0:3]=255;
                px[argb?1:2]=y<h/2?245:15;
                px[argb?2:1]=x<w/2?28:224;
                px[argb?3:0]=y<h/2?15:245;
            }
        }
        if(e==2){must(!movie.frame(1,1,image.data(),stride,image.size(),mode),movie); return;}
        std::vector<float> a(99000), b(99000), both(198000);
        std::vector<int16_t> s(198000);
        std::vector<uint8_t> q(198000);
        for(int i=0;i<frames;i+=repeat){
            int n=std::min(repeat,frames-i);
            for(int y=h/2-20;y<h/2+20;y++){
                auto base=image.data()+size_t(stride)*y;
                for(int bit=0;bit<10;bit++) memset(base+(w/10)*bit*4,(i>>bit)&1 ? 255 : 0,w/10*4);
            }
            must(movie.frame(i,n,image.data(),stride,image.size(),mode),movie);
            if(e==3){must(!movie.finish(),movie);return;}
            if(e==4){movie.cancel();return;}
            while(movie.plan().requested_samples){
                int count=int(std::min<int64_t>(movie.plan().requested_samples,8192));
                int64_t pos=movie.plan().next_sample;
                for(int k=0;k<count;k++){
                    int phase=(pos+k)%rate;
                    a[k]=phase<rate/20?.4f:0.f;
                    b[k]=phase>=rate/2 && phase<rate*11/20?-.3f:0.f;
                    both[channels*k]=a[k];
                    if(channels==2)both[2*k+1]=b[k];
                }
                for(int k=0;k<count*channels;k++){s[k]=int16_t(both[k]*32767);q[k]=uint8_t(128+both[k]*127);}
                const void *in=both.data();
                if(fmt==PCM::Short) in=s.data();
                if(fmt==PCM::UnsignedByte) in=q.data();
                if(fmt==PCM::PlanarFloat) in=a.data();
                must(movie.audio(pos,count,in,fmt,b.data()),movie);
            }
        }
        if(e==5){
            std::ofstream(path)<<"New destination";
            must(!movie.finish(),movie);
            return;
        }
        must(movie.finish(),movie);
        std::cout<<path<<" "<<movie.plan().next_picture<<" pictures and "<<movie.plan().next_sample<<" samples\n";
    }
}
}
int main(int argc,char**argv){
    if(argc!=2 || argv[1][0]!='/')return 2;
    std::string dir=std::string(argv[1])+"/";
    auto hd=[&](int e){render(dir+"AE.mp4",640,360,60,30,1,48000,2,Layout::ARGB,PCM::Short,1,e);};
    hd(2);hd(3);hd(4);
    if(exists(dir+"AE.mp4")) return 4;
    hd(0);hd(1);
    render(dir+"Pr.mp4",640,360,60,30,1,48000,2,Layout::InvertedBGRA,PCM::PlanarFloat,1);
    render(dir+"Frac.mp4",640,360,91,30000,1001,44100,1,Layout::BGRA,PCM::Float,2);
    render(dir+"Rate.mp4",640,360,48,24,1,48000,2,Layout::ARGB,PCM::UnsignedByte,1);
    render(dir+"NoSound.mp4",640,360,10,25,1,0,0,Layout::ARGB,PCM::Float,1);
    render(dir+"Collision.mp4",640,360,3,25,1,0,0,Layout::ARGB,PCM::Float,1,5);
    render(dir+"UHD.mp4",3840,2160,90,30,1,48000,2,Layout::InvertedBGRA,PCM::PlanarFloat,1);
    return 0;
}
