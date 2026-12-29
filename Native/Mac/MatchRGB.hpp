#pragma once
#include <algorithm>
#include <cstddef>
#include <arm_neon.h>
#include <cstring>
#include <dispatch/dispatch.h>
#include "../../Encoder/native/match_math.h"

namespace blood {
// AEIO delivers top-down ARGB. Premiere may return BGRA with either
// orientation. Read the original RGB channels directly after compositing.
// A planar Premiere render skips this conversion entirely.
struct HostPixels {
    const uint8_t *source;
    ptrdiff_t pitch;
    bool argb;
    vImage_Buffer y,uv;
};

static inline MatchPair componentPair(uint8x8_t samples){
    auto pairs=vreinterpret_u16_u8(samples);
    auto even=vand_u16(pairs,vdup_n_u16(255));
    auto odd=vshr_n_u16(pairs,8);
    return {vcvtq_f32_u32(vmovl_u16(even))*(1.f/255.f),vcvtq_f32_u32(vmovl_u16(odd))*(1.f/255.f)};
}
static void renderRGBBand(void *ctx,size_t block){
    auto &image=*static_cast<const HostPixels*>(ctx);
    int width=int(image.y.width);
    size_t last=std::min((block+1)*size_t(16),size_t(image.y.height));
    for(size_t row=block*16;row<last;row+=2){
        auto y=static_cast<uint8_t*>(image.y.data)+row*image.y.rowBytes;
        auto uv=static_cast<uint8_t*>(image.uv.data)+row/2*image.uv.rowBytes;
        for(int x=0;x<width;x+=8){
            MatchPixel e[2],o[2];
            for(int i=0;i<2;++i){
                const uint8_t *p=image.source+ptrdiff_t(row+i)*image.pitch+size_t(x)*4;
                uint8_t tail[32]={};
                if(x+8>width){std::memcpy(tail,p,size_t(width-x)*4);p=tail;}
                auto channels=vld4_u8(p);
                auto r=componentPair(channels.val[image.argb?1:2]);
                auto g=componentPair(channels.val[image.argb?2:1]);
                auto b=componentPair(channels.val[image.argb?3:0]);
                e[i]=match_yuv(r.x,g.x,b.x);
                o[i]=match_yuv(r.y,g.y,b.y);
                match_store(y+i*image.y.rowBytes,x,width,e[i].y,o[i].y);
            }
            match_store(uv,x,width,match_average(e[0].u,o[0].u,e[1].u,o[1].u),
                        match_average(e[0].v,o[0].v,e[1].v,o[1].v));
        }
    }
}
static inline void renderRGB(const uint8_t *source,ptrdiff_t stride,Layout layout,vImage_Buffer y,vImage_Buffer uv){
    if(layout==Layout::InvertedBGRA || layout==Layout::InvertedBGRX){
        source+=ptrdiff_t(y.height-1)*stride;
        stride=-stride;
    }
    HostPixels pixels{source,stride,layout==Layout::ARGB,y,uv};
    dispatch_apply_f((y.height+15)/16,dispatch_get_global_queue(QOS_CLASS_DEFAULT,0),&pixels,renderRGBBand);
}
// Planar host output is already Rec.709. Preserve every code, even
// when the host and destination use different or inverted row strides.
static inline bool packNV12(const Planar& image,uint8_t* y,uint8_t* uv,size_t w,size_t h,size_t pitch,size_t uvPitch){
    if(y && uv && image.y && image.cb && pitch>=w && uvPitch>=w){
        if(image.interleaved){
            if(image.cr || image.crPitch || !be_stream_valid_nv12(w,image.yPitch,image.cbPitch) || benc_last_trap_code())return false;
        }else if(!image.cr || !be_stream_valid420(w,image.yPitch,image.cbPitch,image.crPitch) || benc_last_trap_code())return false;
        if(image.yPitch==int(w) && pitch==w) memcpy(y,image.y,w*h);
        else for(ptrdiff_t i=0;i<ptrdiff_t(h);i++)memcpy(y+pitch*i,image.y+i*image.yPitch,w);
        if(image.interleaved){
            if(image.cbPitch==int(w) && uvPitch==w)memcpy(uv,image.cb,w*h/2);
            else for(ptrdiff_t i=0;i<ptrdiff_t(h/2);i++)memcpy(uv+uvPitch*i,image.cb+i*image.cbPitch,w);
            return true;
        }
        for(ptrdiff_t i=0;i<ptrdiff_t(h/2);i++){
            auto u=image.cb+i*image.cbPitch,v=image.cr+i*image.crPitch;
            auto row=uv+i*uvPitch;
            size_t k=0;
            for(;k+16<=w/2;k+=16){
                uint8x16x2_t block={{vld1q_u8(u+k),vld1q_u8(v+k)}};
                vst2q_u8(row+2*k,block);
            }
            for(;k<w/2;k++){ row[2*k]=u[k];row[2*k+1]=v[k]; }
        }
        return true;
    }
    return false;
}
}
