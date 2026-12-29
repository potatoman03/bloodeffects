#pragma once
// Shared by the encoder and the exporter's independent Premiere frame checks.
// The caller may provide only two rows of luma and one row of chroma.
#include <arm_neon.h>
#include <string.h>
enum { MATCH_AE = 1, MATCH_PR = 2, MATCH_SURFACE = 10 };
typedef struct {
    const uint8_t *yy,*uv;
    uint8_t *y,*c;
    size_t sy,su,dy,du;
    int w,h,mode;
} MatchFrame;
#include "match_math.h"
#define MATCH_INLINE static inline __attribute__((always_inline))
MATCH_INLINE uint8x8_t match_load(const uint8_t *row,int x,int w){
    if(x>=0 && x+8<=w)return vld1_u8(row+x);
    // At edges extend the final pair. Never read from padded pixels.
    uint8_t buf[8];
    for(int j=0;j<8;j+=2){
        int i=x+j<0?0:x+j>w-2?w-2:x+j;
        buf[j]=row[i];
        buf[j+1]=row[i+1];
    }
    return vld1_u8(buf);
}
MATCH_INLINE MatchPair match_split(uint8x8_t data){
    uint16x4_t pairs=vreinterpret_u16_u8(data);
    uint16x4_t lo=vand_u16(pairs,vdup_n_u16(255)),hi=vshr_n_u16(pairs,8);
    return (MatchPair){vcvtq_f32_u32(vmovl_u16(lo)),vcvtq_f32_u32(vmovl_u16(hi))};
}
MATCH_INLINE MatchPair match_blend(MatchPair a,MatchPair b,float t){
    return (MatchPair){vfmaq_n_f32(a.x,b.x-a.x,t),vfmaq_n_f32(a.y,b.y-a.y,t)};
}
MATCH_INLINE MatchF match_code(MatchF x,float base){
    // Account for the normalized 8-bit texture read before converting range.
    return vfmaq_n_f32(match_splat(-base),vdivq_f32(x,match_splat(255)),255.f);
}
MATCH_INLINE MatchF match_comp(MatchF x,int ae){
    if(ae)return match_round(x*255.f)*(1.f/255.f);
    // In a float sequence preserve legal headroom and footroom. The
    // corresponding component code interval is 1 through 254.
    return vminq_f32(vmaxq_f32(x,match_splat(-15.f/219.f)),match_splat(238.f/219.f));
}
// These are the Rec.709 coefficients rounded to 8 decimal places on
// input and 3 on output. Keep operations ordered at f32 precision. Even
// a one-code difference at a rounding boundary can propagate through
// multiple inter-predicted pictures. No calibration frames are used.
MATCH_INLINE MatchPixel match_pixel(MatchF code,MatchPair uv,int ae){
    #pragma clang fp contract(off)
    MatchF y=match_code(code,16.f);
    MatchF cb=match_code(uv.x,128.f),cr=match_code(uv.y,128.f);
    MatchF r,g,b;
    y*=.00456621f;
    r=vfmaq_n_f32(y,cr,.00703036f);
    g=vfmaq_n_f32(vfmaq_n_f32(y,cb,-.00083627f),cr,-.00208984f);
    b=vfmaq_n_f32(y,cb,.00828393f);
    r=match_comp(r,ae);g=match_comp(g,ae);b=match_comp(b,ae);
    return match_yuv(r,g,b);
}
MATCH_INLINE void match_pair_rows(const MatchFrame *p,int k,int ae,uint8_t *dst,uint8_t *out){
    int w=p->w;
    const uint8_t *src=p->yy+(size_t)(2*k)*p->sy,*uv=p->uv+(size_t)k*p->su;
    const uint8_t *a=k?uv-p->su:uv,*b=k+1<p->h/2?uv+p->su:uv;
    for(int x=0;x<w;x+=8){
        MatchPair mid=match_split(match_load(uv,x,w)),right=match_split(match_load(uv,x+2,w));
        MatchPair left=ae?match_split(match_load(uv,x-2,w)):mid;
        MatchPixel e[2],o[2];
        for(int i=0;i<2;i++){
            const uint8_t *other=i?b:a;
            MatchPair luma=match_split(match_load(src+i*p->sy,x,w));
            // Centered chroma in the comp. The sequence samples directly
            // on even columns, with its vertical center offset by 1/8 cell.
            float dy=ae?.25f:i?.375f:.125f;
            MatchPair xm=match_blend(mid,match_split(match_load(other,x,w)),dy);
            MatchPair xr=match_blend(right,match_split(match_load(other,x+2,w)),dy);
            MatchPair xl=ae?match_blend(left,match_split(match_load(other,x-2,w)),dy):xm;
            e[i]=match_pixel(luma.x,ae?match_blend(xm,xl,.25f):xm,ae);
            o[i]=match_pixel(luma.y,match_blend(xm,xr,ae?.25f:.5f),ae);
            match_store(dst+i*p->dy,x,w,e[i].y,o[i].y);
        }
        match_store(out,x,w,match_average(e[0].u,o[0].u,e[1].u,o[1].u),
                            match_average(e[0].v,o[0].v,e[1].v,o[1].v));
    }
}
#undef MATCH_INLINE
