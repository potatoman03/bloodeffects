// Independent scalar Rec. 709 oracle for all AEIO and Premiere RGB row layouts.
#import <Accelerate/Accelerate.h>
#include "Movie.hpp"
#include "MatchRGB.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>
using namespace blood;
using byte=std::uint8_t;
using Color=std::array<byte,3>;
static byte quantize(float v){return byte(std::clamp(std::floor(v),0.f,255.f));}
static void project(const Color& rgb,float &y,float &u,float &v){
    #pragma clang fp contract(off)
    constexpr float scale=1.f/255.f;
    const float r=rgb[0]*scale,g=rgb[1]*scale,b=rgb[2]*scale;
    y=std::fma(r,46.559f,std::fma(g,156.629f,b*15.812f))+16.f;
    u=std::fma(r,-25.664f,std::fma(g,-86.336f,b*112.f))+128.f;
    v=std::fma(r,112.f,std::fma(g,-101.73f,b*(-10.27f)))+128.f;
}
static void check(int w,int h,std::mt19937& rnd){
    const int stride=w*4+17,ys=w+21,cs=w+13;
    std::vector<Color> reference(w*h);
    for(auto &p:reference)p=Color{byte(rnd()),byte(rnd()),byte(rnd())};
    const Color colors[]={{0,0,0},{255,255,255},{255,0,0},{0,255,0},{0,0,255},{0,255,255},{255,0,255},{255,255,0}};
    for(int j=0;j<2;j++)for(int i=0;i<16;i++)reference[j*w+i]=colors[i/2];
    std::vector<byte> targetY(ys*h,0xA1),targetUV(cs*h/2,0x97);
    for(int row=0;row<h;row+=2)for(int x=0;x<w;x+=2){
        float u=0,v=0;
        for(int dy=0;dy<2;dy++)for(int dx=0;dx<2;dx++){
            float l,cb,cr;project(reference[(row+dy)*w+x+dx],l,cb,cr);
            targetY[(row+dy)*ys+x+dx]=quantize(l+.5f);
            u+=(cb+.5f);v+=(cr+.5f);
        }
        targetUV[row/2*cs+x]=quantize(u*.25f);
        targetUV[row/2*cs+x+1]=quantize(v*.25f);
    }
    for(auto layout:{Layout::ARGB,Layout::BGRA,Layout::InvertedBGRA,Layout::InvertedBGRX}){
        bool flip=layout==Layout::InvertedBGRA || layout==Layout::InvertedBGRX;
        std::vector<byte> px(stride*(h-1)+w*4,0x7e),y(ys*h,0xA1),uv(cs*h/2,0x97);
        for(int j=0;j<h;j++)for(int x=0;x<w;x++){
            const auto &p=reference[j*w+x];
            byte *q=px.data()+stride*(flip?h-1-j:j)+x*4;
            if(layout==Layout::ARGB){q[0]=255;q[1]=p[0];q[2]=p[1];q[3]=p[2];}
            else{q[0]=p[2];q[1]=p[1];q[2]=p[0];q[3]=layout==Layout::InvertedBGRX?byte(rnd()):255;}
        }
        renderRGB(px.data(),stride,layout,{y.data(),size_t(h),size_t(w),size_t(ys)},
            {uv.data(),size_t(h/2),size_t(w/2),size_t(cs)});
        assert(y==targetY && uv==targetUV);
    }
}
int main(){
    std::mt19937 rnd{134128};
    for(int w:{16,18,20,22,638,1920,3838,3840})check(w,w==3840?2160:34,rnd);
    puts("RGB orientations, odd strides, 8-pixel tails, Rec. 709 and every output byte passed.");
}
