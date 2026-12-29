/* Blood Encoder modifications, 28 December 2026. See CHANGES-BLOOD.md.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <arm_neon.h>
typedef struct { int dx,dy; } BloodMV;
static inline int blood_probe(const uint8_t *src,const uint8_t *ref,int pitch,int dx,int dy){
    const uint8_t *p=ref+dx+dy*pitch;
    uint16x8_t match=vdupq_n_u16(0);
    #pragma unroll
    for(int j=0;j<8;j++)
        match=vabal_u8(match,vld1_u8(src+j*pitch),vld1_u8(p+j*pitch));
    return vaddvq_u16(match);
}
// Seek translation on a small patch per tile, seeded from adjacent tiles.
// The resulting vectors estimate rate. When enabled they also provide
// candidates that still need a separate full-resolution check.
static inline BloodMV blood_mv(const uint8_t *s,const uint8_t *p,int pitch,BloodMV left,BloodMV top){
    int best=blood_probe(s,p,pitch,0,0);
    int bx=0,by=0;
    if(best<32)return (BloodMV){0,0};
    #define BTRY(xx,yy) do { \
        int tx=(xx),ty=(yy); \
        if((tx!=bx||ty!=by) && tx>=-8 && tx<=8 && ty>=-8 && ty<=8){ \
            int cost=blood_probe(s,p,pitch,tx,ty); \
            if(cost<best){best=cost;bx=tx;by=ty;} \
        } \
    } while(0)
    BTRY(left.dx,left.dy);
    if(best>=32)BTRY(top.dx,top.dy);
    if(best>=40){
        for(int step=4;step>=1 && best>=40;step>>=1){
            int x=bx,y=by;
            BTRY(x-step,y);BTRY(x+step,y);
            if(best<40)break;
            x=bx;BTRY(x,y-step);BTRY(x,y+step);
        }
    }
    #undef BTRY
    return (BloodMV){bx,by};
}

// Zero-lookahead 4:2:0. The estimates below are used only by single-pass
// frame and row rate control, prior to full-resolution macroblock decisions.
static inline int blood_min(int a,int b){return a<b?a:b;}
static void blood_rate_estimate(x264_t *h,x264_frame_t *f,x264_frame_t *prev){
    int pitch=f->i_stride_lowres,width=h->mb.i_mb_width,height=h->mb.i_mb_height;
    int total_i=0,total_p=0,nintra=0;
    BloodMV hints[256]={0};
    assert(width<=2048);

    for(int y=0;y<height;y++){
        const uint8_t *src=f->lowres[0]+y*8*pitch;
        const uint8_t *prior=prev?prev->lowres[0]+y*8*pitch:src;
        int row_i=0,row_p=0;
        int off=0;
        BloodMV left={0};

        for(int x=0;x<width;x+=2){
            if(prev && !(x&7)){
                int column=x>>3;
                if(!(y&3)){
                    int sx=X264_MIN(x+3,width-2),sy=X264_MIN(y+2,height-2);
                    int pos=sx*8+sy*8*pitch;
                    hints[column]=blood_mv(f->lowres[0]+pos,prev->lowres[0]+pos,pitch,left,hints[column]);
                }
                left=hints[column];
                off=(left.dy<0 && !y)||(left.dy>0 && y+1==height)?0:left.dx+left.dy*pitch;
            }
            if(prev && f->blood_trust>0){
                int16_t (*mvs)[2]=f->lowres_mvs[0][0]+y*width+x;
                mvs[0][0]=mvs[1][0]=4*left.dx;
                mvs[0][1]=mvs[1][1]=4*left.dy;
            }
            int ix=(left.dx<0&&!x)||(left.dx>0&&x+2==width)?0:off;
            const uint8_t *a=src+x*8, *b=prior+x*8+ix;
            uint8x16_t above=vld1q_u8(y?a-pitch:a);
            uint16x8_t h1=vdupq_n_u16(0),h2=h1,v1=h1,v2=h1,s1=h1,s2=h1;
            #pragma unroll
            for(int j=0;j<8;j++){
                uint8x16_t p=vld1q_u8(a+j*pitch);
                uint8x16_t q=vld1q_u8(b+j*pitch);
                uint8x8_t lo=vget_low_u8(p),hi=vget_high_u8(p);
                uint8x8_t adjacent=vdup_n_u8(a[j*pitch-(x!=0)]);
                uint8x8_t mid=vdup_laneq_u8(p,7);
                h1=vabal_u8(h1,lo,adjacent);
                h2=vabal_u8(h2,hi,mid);
                v1=vabal_u8(v1,lo,vget_low_u8(above));
                v2=vabal_high_u8(v2,p,above);
                s1=vabal_u8(s1,lo,vget_low_u8(q));
                s2=vabal_high_u8(s2,p,q);
            }
            int intra_l=blood_min(vaddvq_u16(h1),vaddvq_u16(v1))+14;
            int intra_r=blood_min(vaddvq_u16(h2),vaddvq_u16(v2))+14;
            int diff_l=vaddvq_u16(s1)+4, diff_r=vaddvq_u16(s2)+4;
            int inter_l=blood_min(intra_l,diff_l), inter_r=blood_min(intra_r,diff_r);
            if(ix){
                inter_l=blood_min(intra_l,inter_l+5);
                inter_r=blood_min(intra_r,inter_r+5);
            }
            row_i+=intra_l+intra_r;
            row_p+=inter_l+inter_r;
            if(y&&y+1<height){
                if(x){total_i+=intra_l;total_p+=inter_l;nintra+=intra_l<diff_l;}
                if(x+2<width){total_i+=intra_r;total_p+=inter_r;nintra+=intra_r<diff_r;}
            }
        }
        f->i_row_satds[0][0][y]=row_i;
        f->i_row_satds[1][0][y]=row_p;
    }
    f->i_cost_est[0][0]=f->i_cost_est_aq[0][0]=total_i;
    f->i_cost_est[1][0]=f->i_cost_est_aq[1][0]=total_p;
    f->i_intra_mbs[1]=nintra;
    f->b_intra_calculated=1;
}

