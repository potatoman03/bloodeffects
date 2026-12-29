#pragma once
// Rec.709 output transform shared by the command-line pipeline and native
// frame callbacks. Include arm_neon.h and string.h before this header.
// The two inputs use the same four-lane grouping, even for partial tiles.
typedef float32x4_t MatchF;
typedef struct {MatchF x,y;} MatchPair;
typedef struct {MatchF y,u,v;} MatchPixel;
#define MATCH_INLINE static inline __attribute__((always_inline))
MATCH_INLINE MatchF match_splat(float v){return vdupq_n_f32(v);}
MATCH_INLINE MatchF match_round(MatchF f){
    return vrndmq_f32(vminq_f32(vmaxq_f32(f,match_splat(0)),match_splat(255))+.5f);
}
MATCH_INLINE void match_store(uint8_t *row,int x,int w,MatchF even,MatchF odd){
    uint16x4_t a=vmovn_u32(vcvtq_u32_f32(match_round(even)));
    uint16x4_t b=vmovn_u32(vcvtq_u32_f32(match_round(odd)));
    uint8x8_t p=vreinterpret_u8_u16(vorr_u16(a,vshl_n_u16(b,8)));
    if(x+8<=w){vst1_u8(row+x,p);return;}
    uint8_t tmp[8];
    vst1_u8(tmp,p);
    memcpy(row+x,tmp,(size_t)(w-x));
}
MATCH_INLINE MatchF match_dot(MatchF g,MatchF r,MatchF b,float k1,float k2,float k3){
    return vfmaq_n_f32(vfmaq_n_f32(b*k3,g,k1),r,k2);
}
MATCH_INLINE MatchPixel match_yuv(MatchF r,MatchF g,MatchF b){
    #pragma clang fp contract(off)
    MatchPixel p;
    p.y=match_dot(g,r,b,156.629f,46.559f,15.812f)+16.f;
    p.u=match_dot(g,r,b,-86.336f,-25.664f,112.f)+128.f;
    p.v=match_dot(g,r,b,-101.73f,112.f,-10.27f)+128.f;
    return p;
}
MATCH_INLINE MatchF match_average(MatchF a,MatchF b,MatchF c,MatchF d){
    // Apply the half-code offset to each converted pixel before reducing
    // the 2x2 cell. It must stay separate from the +128 chroma center.
    // Row order matters for f32 sums close to a quantization boundary.
    #pragma clang fp reassociate(off)
    MatchF sum=(((a+.5f)+(b+.5f))+(c+.5f))+(d+.5f);
    // The common store function adds the half-code offset for luma.
    return sum*.25f-.5f;
}
#undef MATCH_INLINE
