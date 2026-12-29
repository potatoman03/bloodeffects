/* Part of Blood Encoder's local x264 build.
 * Added 28 December 2026. SPDX-License-Identifier: GPL-2.0-or-later
 * Unmodified upstream files carry their original notices. See COPYING.
 */
// ARM64 P-skip candidate. Only 8-bit progressive 4:2:0 CAVLC
// single-reference, unconstrained, no-weight P slices with no deblocking.
// Invoked strictly between the first and last macroblocks of each full row.
#include <arm_neon.h>

static ALWAYS_INLINE int blood_can_run(x264_t *h) {
    return !PARAM_INTERLACED && CHROMA_FORMAT == CHROMA_420 && BIT_DEPTH == 8 &&
        h->sh.i_type==SLICE_TYPE_P && !h->param.b_cabac && !h->param.b_intra_refresh &&
        h->sh.i_disable_deblocking_filter_idc==1 && !h->param.b_constrained_intra &&
        h->i_ref[0]==1 && h->i_thread_frames==1 && !h->param.analyse.i_subpel_refine &&
        !h->param.i_slice_max_size && !h->param.i_slice_max_mbs && !h->param.analyse.i_weighted_pred &&
        !h->param.analyse.b_mb_info && !h->param.rc.i_aq_mode && !h->mb.b_lossless &&
        h->param.analyse.b_fast_pskip && h->mb.i_mb_width>=4;
}

static ALWAYS_INLINE int blood_energy(const uint8_t *src, intptr_t stride,
                                     const uint8_t *ref, intptr_t rs, int rows,
                                     int clip, int mirror) {
    uint32x4_t a=vdupq_n_u32(0),b=a;
    uint8x16_t peak=vdupq_n_u8(0);
    uint16x8_t sums=vdupq_n_u16(0);
    #pragma unroll
    for(int i=0;i<rows;i++){
        uint8x16_t s=vld1q_u8(src+i*stride),r=vld1q_u8(ref+i*rs);
        if(mirror){
            s=rows==16?vrev64q_u8(s):vreinterpretq_u8_u16(vrev64q_u16(vreinterpretq_u16_u8(s)));
            s=vextq_u8(s,s,8);
        }
        uint8x16_t d=vabdq_u8(s,r);
        if(i&1)a=vdotq_u32(a,d,d);else b=vdotq_u32(b,d,d);
        peak=vmaxq_u8(peak,d);
        sums=vaddq_u16(sums,vsubl_u8(vget_low_u8(s),vget_low_u8(r)));
        sums=vaddq_u16(sums,vsubl_high_u8(s,r));
    }
    int error=vaddvq_u32(vaddq_u32(a,b));
    int high=vmaxvq_u8(peak);
    if(error>clip || high*high*(rows==16?12:6)>clip+72)return 0;
    // A low total error alone would let a short fade or a thin glyph stall.
    // Reject half-level channel shifts and conspicuous local outliers.
    int16x8_t bias=vreinterpretq_s16_u16(sums);
    if(rows==16)return abs(vaddlvq_s16(bias))<128;
    int16x4_t lo=vget_low_s16(bias),hi=vget_high_s16(bias);
    return abs(vaddlv_s16(vuzp1_s16(lo,hi)))<32 && abs(vaddlv_s16(vuzp2_s16(lo,hi)))<32;
}

static ALWAYS_INLINE int blood_candidate(x264_t *h,int mx,int my,int idx,int clip) {
    const int s4=h->mb.i_b4_stride, s8=h->mb.i_b8_stride;
    const int b4=4*(s4*my+mx),b8=2*(s8*my+mx);
    // Never consult interior state written by another slice. With both A and B
    // at ref zero and identical MVs, the standard P-skip predictor is known
    // regardless of C, including the special zero-vector case.
    if(idx-h->mb.i_mb_stride < h->sh.i_first_mb || h->mb.ref[0][b8-1]!=0 || h->mb.ref[0][b8-s8]!=0)return 0;
    int16_t (*vectors)[2]=h->mb.mv[0];
    uint32_t vector=M32(vectors[b4-1]);
    if(vector!=M32(vectors[b4-s4]) || (vector&0x00070007))return 0;
    int x=mx*16,y=my*16;
    int rx=x+vectors[b4-1][0]/4,ry=y+vectors[b4-1][1]/4;
    // An edge, weighted, or sub-sample vector always takes the original route.
    if(rx<0 || ry<0 || rx+16>h->param.i_width || ry+16>h->param.i_height)return 0;
    x264_frame_t *ref=h->fref[0][0], *src=h->fenc, *dst=h->fdec;
    int rs0=ref->i_stride[0],rs1=ref->i_stride[1];
    uint8_t *luma=ref->plane[0]+rs0*ry+rx;
    uint8_t *chroma=ref->plane[1]+rs1*(ry/2)+rx;
    int ss=src->blood_stride[0],cs=src->blood_stride[1];
    int sx=src->blood_mirror?h->param.i_width-16-x:x;
    const uint8_t *fenc=src->blood_plane[0]+ss*y+sx;
    const uint8_t *cenc=src->blood_plane[1]+cs*(y/2)+sx;
    if(src->blood_mirror){
        if(!blood_energy(fenc,ss,luma,rs0,16,clip,1))return 0;
        if(!blood_energy(cenc,cs,chroma,rs1,8,clip/5+8,1))return 0;
    }else{
        if(!blood_energy(fenc,ss,luma,rs0,16,clip,0))return 0;
        static const uint8_t neutral[16]={128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128};
        if(src->blood_mono){cenc=neutral;cs=0;}
        if(!blood_energy(cenc,cs,chroma,rs1,8,clip/5+8,0))return 0;
    }
    // Reconstruct the new reference from the prediction the decoder will
    // derive. No packets or prior outputs are read by this optimization.
    uint8_t *out=dst->plane[0]+dst->i_stride[0]*y+x;
    uint8_t *outc=dst->plane[1]+dst->i_stride[1]*(y/2)+x;
    #pragma unroll
    for(int i=0;i<16;i++)vst1q_u8(out+dst->i_stride[0]*i,vld1q_u8(luma+rs0*i));
    #pragma unroll
    for(int i=0;i<8;i++)vst1q_u8(outc+dst->i_stride[1]*i,vld1q_u8(chroma+rs1*i));
    uint8_t *bottom=h->intra_border_backup[my&1][1]+x;
    uint8x8x2_t uv=vld2_u8(chroma+rs1*7);
    vst1_u8(bottom,uv.val[0]);vst1_u8(bottom+8,uv.val[1]);
    vst1q_u8(h->intra_border_backup[my&1][0]+x,vld1q_u8(luma+rs0*15));
    // Keep the state consulted by later MBs, rate control and future P frames.
    h->mb.i_mb_x=mx; h->mb.i_mb_y=my; h->mb.i_mb_xy=idx;
    h->mb.i_b4_xy=b4;h->mb.i_b8_xy=b8;
    h->mb.type[idx]=h->mb.i_type=P_SKIP;
    h->mb.partition[idx]=h->mb.i_partition=D_16x16;
    h->mb.slice_table[idx]=h->sh.i_first_mb;
    h->mb.i_mb_prev_xy=idx;
    h->mb.i_cbp_luma=h->mb.i_cbp_chroma=h->mb.cbp[idx]=0;
    h->mb.i_last_dqp=0;
    h->mb.qp[idx]=h->mb.i_qp=h->mb.i_last_qp;
    h->mb.mb_transform_size[idx]=h->mb.b_transform_8x8=0;
    memset(h->mb.intra4x4_pred_mode[idx],I_PRED_4x4_DC,8);
    memset(h->mb.non_zero_count[idx],0,48);
    M16(h->mb.ref[0]+b8)=M16(h->mb.ref[0]+b8+s8)=0;
    M32(h->mb.mvr[0][0][idx])=0;
    uint8x16_t row=vreinterpretq_u8_u32(vdupq_n_u32(vector));
    for(int i=0;i<4;i++)vst1q_u8((uint8_t*)&vectors[b4+s4*i],row);
    h->stat.frame.i_mb_count[P_SKIP]++;
    x264_ratecontrol_mb(h,0);
    return 1;
}

